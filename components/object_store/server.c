#include <microkit.h>
#include <stddef.h>
#include <stdint.h>

#include "object_store.h"
#include "object_store_protocol.h"
#include "monitor_protocol.h"

#define CONTROL_STAGING_BUFFER \
    ((uint8_t *)(uintptr_t)INFINOS_OBJECT_STORE_STAGING_ADDRESS)

#define FILESYSTEM_STAGING_BUFFER \
    ((uint8_t *)(uintptr_t)INFINOS_FILESYSTEM_OBJECT_STORE_STAGING_ADDRESS)

static void id_to_words(const infinos_object_id_t id, uint64_t words[4])
{
    for (size_t word = 0; word < INFINOS_OBJECT_STORE_ID_WORDS; word++) {
        uint64_t value = 0;

        for (size_t byte = 0; byte < 8U; byte++) {
            value |= (uint64_t)id[word * 8U + byte] << (byte * 8U);
        }

        words[word] = value;
    }
}

static void words_to_id(const uint64_t words[4], infinos_object_id_t id)
{
    for (size_t word = 0; word < INFINOS_OBJECT_STORE_ID_WORDS; word++) {
        for (size_t byte = 0; byte < 8U; byte++) {
            id[word * 8U + byte] =
                (uint8_t)(words[word] >> (byte * 8U));
        }
    }
}

static microkit_msginfo respond(uint32_t status, uint32_t count)
{
    microkit_mr_set(0, status);
    return microkit_msginfo_new(0, (seL4_Uint16)count);
}

static uint32_t monitor_validate(
    uint64_t lease_id,
    const uint64_t object_id[INFINOS_MONITOR_ID_WORDS])
{
    if (lease_id == 0U) {
        return INFINOS_MONITOR_STATUS_NOT_FOUND;
    }

    microkit_mr_set(0, INFINOS_MONITOR_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_MONITOR_OP_VALIDATE_LEASE);
    microkit_mr_set(2, lease_id);

    for (size_t i = 0; i < INFINOS_MONITOR_ID_WORDS; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), object_id[i]);
    }

    microkit_dbg_puts("INFINOS|OBJECT_STORE: monitor IPC entering\n");
    microkit_msginfo response = microkit_ppcall(
        /* marker */
        INFINOS_OBJECT_STORE_MONITOR_CHANNEL,
        microkit_msginfo_new(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_VALIDATE_REQUEST_WORDS));
    microkit_dbg_puts("INFINOS|OBJECT_STORE: monitor IPC returned\n");

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_MONITOR_RESPONSE_WORDS) {
        return INFINOS_MONITOR_STATUS_DENIED;
    }

    return (uint32_t)microkit_mr_get(0);
}

microkit_msginfo protected(microkit_channel ch,
                           microkit_msginfo msginfo)
{
    uint8_t *staging_buffer;

    if (ch == 0U) {
        staging_buffer = CONTROL_STAGING_BUFFER;
    } else if (ch == INFINOS_OBJECT_STORE_FILESYSTEM_ENDPOINT) {
        staging_buffer = FILESYSTEM_STAGING_BUFFER;
    } else {
        return respond(INFINOS_OBJECT_STORE_STATUS_DENIED, 1);
    }

    const seL4_Word label = microkit_msginfo_get_label(msginfo);
    const seL4_Word count = microkit_msginfo_get_count(msginfo);

    if (label != INFINOS_OBJECT_STORE_MSG || count < 2U) {
        return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
    }

    const uint32_t version = (uint32_t)microkit_mr_get(0);
    const uint32_t operation = (uint32_t)microkit_mr_get(1);

    if (version != INFINOS_OBJECT_STORE_PROTOCOL_VERSION) {
        return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
    }

    if (operation == INFINOS_OBJECT_STORE_OP_STATS) {
        if (count != INFINOS_OBJECT_STORE_STATS_REQUEST_WORDS) {
            return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
        }

        microkit_mr_set(0, INFINOS_OBJECT_STORE_STATUS_OK);
        microkit_mr_set(1, infinos_object_store_count());
        microkit_mr_set(2, INFINOS_OBJECT_STORE_MAX_OBJECTS);
        microkit_mr_set(3, infinos_object_store_bytes_used());
        microkit_mr_set(
            4,
            INFINOS_OBJECT_STORE_MAX_OBJECTS *
            INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE);
        microkit_mr_set(
            5,
            INFINOS_OBJECT_STORE_MAX_OBJECTS -
            infinos_object_store_count());

        return microkit_msginfo_new(
            0, INFINOS_OBJECT_STORE_STATS_RESPONSE_WORDS);
    }

    if (operation == INFINOS_OBJECT_STORE_OP_PUT) {
        if (count != INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS) {
            return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
        }

        const uint32_t size = (uint32_t)microkit_mr_get(2);

        if (size > (ch == 0U
                ? INFINOS_OBJECT_STORE_STAGING_SIZE
                : INFINOS_FILESYSTEM_OBJECT_STORE_STAGING_SIZE)) {
            return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
        }

        infinos_object_id_t object_id;
        infinos_object_status_t status = infinos_object_store_put(
            staging_buffer, size, object_id);

        if (status != INFINOS_OBJECT_OK) {
            return respond((uint32_t)status, 1);
        }

        uint64_t words[INFINOS_OBJECT_STORE_ID_WORDS];
        id_to_words(object_id, words);

        for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
            microkit_mr_set((seL4_Uint8)(i + 1U), words[i]);
        }

        microkit_mr_set(0, INFINOS_OBJECT_STORE_STATUS_OK);
        return microkit_msginfo_new(0,
            INFINOS_OBJECT_STORE_PUT_RESPONSE_WORDS);
    }

    if (operation == INFINOS_OBJECT_STORE_OP_GET) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE: GET handler entered\n");
        if (count != INFINOS_OBJECT_STORE_GET_REQUEST_WORDS) {
            return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
        }

        const uint64_t lease_id = microkit_mr_get(2);
        uint64_t words[INFINOS_OBJECT_STORE_ID_WORDS];

        for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
            words[i] = microkit_mr_get((seL4_Uint8)(i + 3U));
        }

        infinos_object_id_t object_id;
        words_to_id(words, object_id);

        /*
         * Enforce authorization at the data boundary. Do not look up the
         * object or modify shared staging memory until Monitor approves.
         */
        if (monitor_validate(lease_id, words) !=
            INFINOS_MONITOR_STATUS_OK) {
            return respond(INFINOS_OBJECT_STORE_STATUS_DENIED, 1);
        }

        const uint8_t *object_data = NULL;
        size_t object_size = 0;

        infinos_object_status_t status = infinos_object_store_get(
            object_id, &object_data, &object_size);

        if (status != INFINOS_OBJECT_OK) {
            return respond((uint32_t)status, 1);
        }

        if (object_size > (ch == 0U
                ? INFINOS_OBJECT_STORE_STAGING_SIZE
                : INFINOS_FILESYSTEM_OBJECT_STORE_STAGING_SIZE)) {
            return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
        }

        for (size_t i = 0; i < object_size; i++) {
            staging_buffer[i] = object_data[i];
        }

        microkit_mr_set(0, INFINOS_OBJECT_STORE_STATUS_OK);
        microkit_mr_set(1, object_size);
        return microkit_msginfo_new(0,
            INFINOS_OBJECT_STORE_GET_RESPONSE_WORDS);
    }

    return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
}

void init(void)
{
    infinos_object_store_init();
    microkit_dbg_puts("INFINOS|OBJECT_STORE: passive service ready\n");
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|OBJECT_STORE: unexpected notification\n");
}
