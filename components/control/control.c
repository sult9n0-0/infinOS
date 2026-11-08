#include <microkit.h>
#include <stddef.h>
#include <stdint.h>
#include "task_protocol.h"
#include "object_store_protocol.h"

static int check_worker_request(uint32_t label,
                                uint32_t count,
                                uint32_t version,
                                uint32_t task_id,
                                uint32_t payload,
                                infinos_status_t expected)
{
    microkit_msginfo request = microkit_msginfo_new(label, count);

    microkit_mr_set(0, version);
    microkit_mr_set(1, task_id);
    microkit_mr_set(2, payload);

    microkit_msginfo response = microkit_ppcall(0, request);

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != 1) {
        return 0;
    }

    infinos_task_response_t result = {
        .status = (infinos_status_t)microkit_mr_get(0)
    };

    return result.status == expected;
}


static int test_object_store(void)
{
    static const uint8_t sample[] = {
        'I', 'n', 'f', 'i', 'n', 'O', 'S', 0,
        'i', 'm', 'm', 'u', 't', 'a', 'b', 'l', 'e'
    };

    uint8_t *staging =
        (uint8_t *)(uintptr_t)INFINOS_OBJECT_STORE_STAGING_ADDRESS;

    for (size_t i = 0; i < sizeof(sample); i++) {
        staging[i] = sample[i];
    }

    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_PUT);
    microkit_mr_set(2, sizeof(sample));

    microkit_msginfo put_response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(INFINOS_OBJECT_STORE_MSG,
                             INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS));

    if (microkit_msginfo_get_label(put_response) != 0 ||
        microkit_msginfo_get_count(put_response) !=
            INFINOS_OBJECT_STORE_PUT_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_OBJECT_STORE_STATUS_OK) {
        return 0;
    }

    uint64_t id_words[INFINOS_OBJECT_STORE_ID_WORDS];

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        id_words[i] = microkit_mr_get((seL4_Uint8)(i + 1U));
    }

    /* Clear the staging area to prove GET repopulates it. */
    for (size_t i = 0; i < sizeof(sample); i++) {
        staging[i] = 0;
    }

    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_GET);

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        microkit_mr_set((seL4_Uint8)(i + 2U), id_words[i]);
    }

    microkit_msginfo get_response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(INFINOS_OBJECT_STORE_MSG,
                             INFINOS_OBJECT_STORE_GET_REQUEST_WORDS));

    if (microkit_msginfo_get_label(get_response) != 0 ||
        microkit_msginfo_get_count(get_response) !=
            INFINOS_OBJECT_STORE_GET_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_OBJECT_STORE_STATUS_OK ||
        microkit_mr_get(1) != sizeof(sample)) {
        return 0;
    }

    for (size_t i = 0; i < sizeof(sample); i++) {
        if (staging[i] != sample[i]) {
            return 0;
        }
    }

    return 1;
}

#define CHECK_IPC(name, label, count, version, task, payload, expected) \
    do { \
        if (check_worker_request(label, count, version, task, payload, \
                                 expected)) { \
            microkit_dbg_puts("INFINOS|IPC_TEST: PASS: " name "\n"); \
        } else { \
            microkit_dbg_puts("INFINOS|IPC_TEST: FAIL: " name "\n"); \
            return; \
        } \
    } while (0)

void init(void)
{
    microkit_dbg_puts("INFINOS|CONTROL: started\n");

    /* Valid request */
    CHECK_IPC("valid request",
              INFINOS_MSG_TASK, 3,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_OK);

    /* Invalid message metadata */
    CHECK_IPC("invalid message label",
              99, 3,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_INVALID);

    CHECK_IPC("short message",
              INFINOS_MSG_TASK, 2,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_INVALID);

    CHECK_IPC("oversized application message",
              INFINOS_MSG_TASK, 17,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_INVALID);

    /* Invalid protocol fields */
    CHECK_IPC("unsupported protocol version",
              INFINOS_MSG_TASK, 3,
              99,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_UNSUPPORTED_VERSION);

    CHECK_IPC("unsupported task",
              INFINOS_MSG_TASK, 3,
              INFINOS_PROTOCOL_VERSION,
              99, 42,
              INFINOS_STATUS_DENIED);

    CHECK_IPC("invalid task payload",
              INFINOS_MSG_TASK, 3,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 43,
              INFINOS_STATUS_INVALID);

    microkit_dbg_puts("INFINOS|CONTROL: all IPC tests passed\n");

    if (test_object_store()) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: publish/get round-trip\n");
    } else {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: publish/get round-trip\n");
        return;
    }
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|CONTROL: unexpected notification\n");
}
