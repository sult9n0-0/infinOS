#include <microkit.h>
#include <stddef.h>
#include <stdint.h>

#include "object_store.h"
#include "object_store_protocol.h"
#include "monitor_protocol.h"
#include "storage_protocol.h"
#include "disk_backend.h"

#define CONTROL_STAGING_BUFFER \
    ((uint8_t *)(uintptr_t)INFINOS_OBJECT_STORE_STAGING_ADDRESS)


#define OBJECT_STORE_STORAGE_STAGING \
    ((uint8_t *)(uintptr_t)INFINOS_STORAGE_OBJECT_STORE_STAGING_ADDRESS)

_Static_assert(
    INFINOS_STORAGE_SECTOR_SIZE == 512U,
    "Object-store backend requires 512-byte sectors");

_Static_assert(
    INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ==
        INFINOS_STORAGE_OBJECT_STORE_STAGING_SIZE,
    "Object-store batch staging must fit the maximum object");

static infinos_object_store_persistence_t disk_persistence;
static uint32_t object_store_init_state;
static uint32_t object_store_init_failure_status;

static int object_store_storage_transfer(
    uint32_t operation,
    uint64_t sector)
{
    microkit_mr_set(0, INFINOS_STORAGE_PROTOCOL_VERSION);
    microkit_mr_set(1, operation);
    microkit_mr_set(2, sector);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_STORAGE_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_STORAGE_MSG,
            INFINOS_STORAGE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE: storage IPC label failure\n");
        return 0;
    }

    if (microkit_msginfo_get_count(response) !=
        INFINOS_STORAGE_RESPONSE_WORDS) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE: storage IPC count failure\n");
        return 0;
    }

    if (microkit_mr_get(0) != INFINOS_STORAGE_STATUS_OK) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE: storage IPC status failure\n");
        return 0;
    }

    if (microkit_mr_get(1) != INFINOS_STORAGE_SECTOR_SIZE) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE: storage IPC size failure\n");
        return 0;
    }

    return 1;
}

static int object_store_storage_read(
    uint64_t sector,
    uint8_t buffer[512])
{
    if (buffer == NULL ||
        !object_store_storage_transfer(
            INFINOS_STORAGE_OP_READ_SECTOR, sector)) {
        return -1;
    }

    for (size_t i = 0; i < 512U; ++i) {
        buffer[i] = OBJECT_STORE_STORAGE_STAGING[i];
    }

    return 0;
}

static int object_store_storage_write(
    uint64_t sector,
    const uint8_t buffer[512])
{
    if (buffer == NULL) {
        return -1;
    }

    for (size_t i = 0; i < 512U; ++i) {
        OBJECT_STORE_STORAGE_STAGING[i] = buffer[i];
    }

    return object_store_storage_transfer(
        INFINOS_STORAGE_OP_WRITE_SECTOR, sector) ? 0 : -1;
}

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

static uint32_t object_store_protocol_status(
    infinos_object_status_t status)
{
    switch (status) {
    case INFINOS_OBJECT_OK:
        return INFINOS_OBJECT_STORE_STATUS_OK;
    case INFINOS_OBJECT_INVALID:
        return INFINOS_OBJECT_STORE_STATUS_INVALID;
    case INFINOS_OBJECT_NOT_FOUND:
        return INFINOS_OBJECT_STORE_STATUS_NOT_FOUND;
    case INFINOS_OBJECT_CAPACITY:
        return INFINOS_OBJECT_STORE_STATUS_CAPACITY;
    case INFINOS_OBJECT_INTEGRITY_ERROR:
        return INFINOS_OBJECT_STORE_STATUS_INTEGRITY;
    case INFINOS_OBJECT_IO_ERROR:
    default:
        return INFINOS_OBJECT_STORE_STATUS_IO;
    }
}

static uint32_t object_store_ensure_persistent(void)
{
    if (object_store_init_state == 1U) {
        return INFINOS_OBJECT_STORE_STATUS_OK;
    }

    if (object_store_init_state == 2U) {
        return object_store_init_failure_status;
    }

    if (infinos_object_store_disk_backend_init_with_batch_io(
            object_store_storage_read,
            object_store_storage_write,
            NULL,
            NULL,
            INFINOS_OBJECT_STORE_DISK_START_SECTOR,
            &disk_persistence) != 0) {
        object_store_init_failure_status =
            INFINOS_OBJECT_STORE_STATUS_IO;
        object_store_init_state = 2U;
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE: disk backend initialization failed\\n");
        return object_store_init_failure_status;
    }

    infinos_object_status_t status =
        infinos_object_store_init_persistent(&disk_persistence);

    if (status != INFINOS_OBJECT_OK) {
        object_store_init_failure_status =
            object_store_protocol_status(status);
        object_store_init_state = 2U;
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE: persistent recovery failed\\n");
        return object_store_init_failure_status;
    }

    object_store_init_state = 1U;
    microkit_dbg_puts(
        "INFINOS|OBJECT_STORE: persistent recovery successful\\n");
    return INFINOS_OBJECT_STORE_STATUS_OK;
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

        uint32_t init_status = object_store_ensure_persistent();
        if (init_status != INFINOS_OBJECT_STORE_STATUS_OK) {
            return respond(init_status, 1);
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

        uint32_t init_status = object_store_ensure_persistent();
        if (init_status != INFINOS_OBJECT_STORE_STATUS_OK) {
            microkit_mr_set(1, 101U);
            return respond(init_status, 2);
        }

        infinos_object_id_t object_id;
        infinos_object_status_t status = infinos_object_store_put(
            staging_buffer, size, object_id);

        if (status != INFINOS_OBJECT_OK) {
            microkit_mr_set(1, (uint32_t)status);
            return respond(object_store_protocol_status(status), 2);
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

        uint32_t init_status = object_store_ensure_persistent();
        if (init_status != INFINOS_OBJECT_STORE_STATUS_OK) {
            microkit_dbg_puts("INFINOS|OBJECT_STORE: GET persistent init failed\n");
            return respond(init_status, 1);
        }

        size_t object_size = 0U;
        size_t staging_size = ch == 0U
            ? INFINOS_OBJECT_STORE_STAGING_SIZE
            : INFINOS_FILESYSTEM_OBJECT_STORE_STAGING_SIZE;

        infinos_object_status_t status = infinos_object_store_read(
            object_id, 0U, staging_buffer, staging_size, &object_size);

        if (status != INFINOS_OBJECT_OK) {
            microkit_dbg_puts("INFINOS|OBJECT_STORE: GET read failed\\n");
            return respond(object_store_protocol_status(status), 1);
        }

        microkit_dbg_puts("INFINOS|OBJECT_STORE: GET read successful\\n");

        microkit_mr_set(0, INFINOS_OBJECT_STORE_STATUS_OK);
        microkit_mr_set(1, object_size);
        return microkit_msginfo_new(0,
            INFINOS_OBJECT_STORE_GET_RESPONSE_WORDS);
    }

    if (operation == INFINOS_OBJECT_STORE_OP_GC) {
        if (ch != INFINOS_OBJECT_STORE_FILESYSTEM_ENDPOINT ||
            count != INFINOS_OBJECT_STORE_GC_REQUEST_WORDS) {
            return respond(INFINOS_OBJECT_STORE_STATUS_DENIED, 1);
        }

        uint32_t live_count = (uint32_t)microkit_mr_get(2);
        if (live_count > INFINOS_OBJECT_STORE_MAX_OBJECTS ||
            live_count * INFINOS_SHA256_DIGEST_SIZE >
                INFINOS_FILESYSTEM_OBJECT_STORE_STAGING_SIZE) {
            return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
        }

        uint32_t init_status = object_store_ensure_persistent();
        if (init_status != INFINOS_OBJECT_STORE_STATUS_OK) {
            return respond(init_status, 1);
        }

        uint32_t verify_ms = 0U;
        uint32_t scan_remove_ms = 0U;
        infinos_object_store_gc_timing_t timing = {0};

        infinos_object_status_t status =
            infinos_object_store_collect_detailed(
                (const infinos_object_id_t *)staging_buffer,
                live_count, &verify_ms, &scan_remove_ms, &timing);

        microkit_dbg_puts("INFINOS|GC_BREAKDOWN: scan_ms=");
        microkit_dbg_put32(timing.scan_ms);
        microkit_dbg_puts(" match_ms=");
        microkit_dbg_put32(timing.match_ms);
        microkit_dbg_puts(" remove_ms=");
        microkit_dbg_put32(timing.remove_ms);
        microkit_dbg_puts(" commit_ms=");
        microkit_dbg_put32(timing.commit_ms);
        microkit_dbg_puts("\n");

        uint32_t protocol_status = object_store_protocol_status(status);
        if (protocol_status != INFINOS_OBJECT_STORE_STATUS_OK)
            return respond(protocol_status, 1);

        microkit_mr_set(0, protocol_status);
        microkit_mr_set(1, verify_ms);
        microkit_mr_set(2, scan_remove_ms);

        return microkit_msginfo_new(
            0, INFINOS_OBJECT_STORE_GC_RESPONSE_WORDS);
    }

    return respond(INFINOS_OBJECT_STORE_STATUS_INVALID, 1);
}

void init(void)
{
    object_store_init_state = 0U;
    object_store_init_failure_status = INFINOS_OBJECT_STORE_STATUS_IO;

    microkit_dbg_puts(
        "INFINOS|OBJECT_STORE: passive persistent service ready\\n");
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|OBJECT_STORE: unexpected notification\n");
}
