#include <microkit.h>
#include "task_protocol.h"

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
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|CONTROL: unexpected notification\n");
}
