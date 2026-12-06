#include <microkit.h>
#include <stddef.h>
#include <stdint.h>

#include "filesystem.h"
#include "filesystem_protocol.h"
#include "object_store_protocol.h"
#include "storage_protocol.h"
#include "disk_format.h"
#include "disk_io.h"
#include "disk_mount.h"
#include "disk_commit.h"

#define FS_CONTROL_STAGING \
    ((uint8_t *)(uintptr_t)INFINFS_CONTROL_STAGING_ADDRESS)

#define FS_OBJECT_STAGING \
    ((uint8_t *)(uintptr_t)INFINFS_OBJECT_STORE_STAGING_ADDRESS)

#define FS_STORAGE_STAGING \
    ((uint8_t *)(uintptr_t)INFINOS_STORAGE_STAGING_ADDRESS)


_Static_assert(
    INFINOS_STORAGE_SECTOR_SIZE == INFINFS_DISK_SECTOR_SIZE,
    "Storage and filesystem sector sizes must match");

static int storage_transfer(uint32_t operation, uint32_t sector)
{
    microkit_mr_set(0, INFINOS_STORAGE_PROTOCOL_VERSION);
    microkit_mr_set(1, operation);
    microkit_mr_set(2, sector);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_STORAGE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_STORAGE_MSG,
            INFINOS_STORAGE_REQUEST_WORDS));

    return microkit_msginfo_get_label(response) == 0 &&
           microkit_msginfo_get_count(response) ==
               INFINOS_STORAGE_RESPONSE_WORDS &&
           microkit_mr_get(0) == INFINOS_STORAGE_STATUS_OK &&
           microkit_mr_get(1) == INFINOS_STORAGE_SECTOR_SIZE;
}

static int storage_disk_read(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    (void)context;

    if (buffer == NULL ||
        !storage_transfer(INFINOS_STORAGE_OP_READ_SECTOR, sector)) {
        return 0;
    }

    for (uint32_t i = 0; i < INFINFS_DISK_SECTOR_SIZE; i++) {
        buffer[i] = FS_STORAGE_STAGING[i];
    }

    return 1;
}

static int storage_disk_write(
    void *context,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    (void)context;

    if (buffer == NULL) {
        return 0;
    }

    for (uint32_t i = 0; i < INFINFS_DISK_SECTOR_SIZE; i++) {
        FS_STORAGE_STAGING[i] = buffer[i];
    }

    return storage_transfer(INFINOS_STORAGE_OP_WRITE_SECTOR, sector);
}

static const infinfs_disk_io_t disk_io = {
    .context = NULL,
    .read = storage_disk_read,
    .write = storage_disk_write
};

static int filesystem_disk_mounted;
static infinfs_restore_node_t filesystem_stats_snapshot[INFINFS_MAX_NODES];

static infinfs_restore_node_t metadata_before[INFINFS_MAX_NODES];
static infinfs_restore_node_t metadata_after[INFINFS_MAX_NODES];

static infinfs_status_t filesystem_mutation_begin(void)
{
    if (!filesystem_disk_mounted) {
        return INFINFS_OK;
    }

    return infinfs_snapshot(metadata_before);
}

static infinfs_status_t filesystem_mutation_finish(
    infinfs_status_t status)
{
    if (status != INFINFS_OK || !filesystem_disk_mounted) {
        return status;
    }

    if (infinfs_snapshot(metadata_after) != INFINFS_OK ||
        infinfs_disk_commit(&disk_io, metadata_after) != INFINFS_OK) {
        (void)infinfs_restore(metadata_before);

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: metadata commit failed; "
            "namespace rolled back\\n");

        return INFINFS_STORAGE_ERROR;
    }

    return INFINFS_OK;
}

static int storage_smoke_test(void)
{
    const uint32_t test_sector = 524287U;
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE];

    microkit_dbg_puts(
        "INFINOS|STORAGE_TEST: checking persisted sector\n");

    if (!infinfs_disk_read(&disk_io, test_sector, sector)) {
        microkit_dbg_puts(
            "INFINOS|STORAGE_TEST: FAIL: persisted sector read\n");
        return 0;
    }

    for (uint32_t i = 0; i < INFINFS_DISK_SECTOR_SIZE; i++) {
        uint8_t expected = (uint8_t)(i * 37U + 0x5AU);

        if (sector[i] != expected) {
            microkit_dbg_puts(
                "INFINOS|STORAGE_TEST: FAIL: persistence mismatch\n");
            return 0;
        }
    }

    microkit_dbg_puts(
        "INFINOS|STORAGE_TEST: PASS: data survived reboot\n");
    return 1;
}

static void id_to_words(
    const uint8_t id[INFINFS_OBJECT_ID_SIZE], uint64_t words[4])
{
    for (size_t i = 0; i < 4U; i++) {
        words[i] = 0U;
        for (size_t j = 0; j < 8U; j++) {
            words[i] |= (uint64_t)id[i * 8U + j] << (j * 8U);
        }
    }
}

static void words_to_id(
    const uint64_t words[4], uint8_t id[INFINFS_OBJECT_ID_SIZE])
{
    for (size_t i = 0; i < 4U; i++) {
        for (size_t j = 0; j < 8U; j++) {
            id[i * 8U + j] = (uint8_t)(words[i] >> (j * 8U));
        }
    }
}

static microkit_msginfo respond(uint32_t status, uint32_t value)
{
    microkit_mr_set(0, status);
    microkit_mr_set(1, value);
    return microkit_msginfo_new(0, INFINFS_RESPONSE_WORDS);
}

static uint32_t protocol_status(infinfs_status_t status)
{
    switch (status) {
    case INFINFS_OK:
        return INFINFS_STATUS_OK;
    case INFINFS_INVALID:
    case INFINFS_NOT_DIRECTORY:
    case INFINFS_IS_DIRECTORY:
        return INFINFS_STATUS_INVALID;
    case INFINFS_NOT_FOUND:
        return INFINFS_STATUS_NOT_FOUND;
    case INFINFS_EXISTS:
        return INFINFS_STATUS_EXISTS;
    case INFINFS_NO_SPACE:
        return INFINFS_STATUS_NO_SPACE;
    case INFINFS_NOT_EMPTY:
        return INFINFS_STATUS_NOT_EMPTY;
    case INFINFS_BUFFER_SMALL:
        return INFINFS_STATUS_BUFFER_SMALL;
    case INFINFS_STORAGE_ERROR:
    default:
        /* Fail closed when storage or authorization cannot be verified. */
        return INFINFS_STATUS_DENIED;
    }
}

static infinfs_status_t object_store_put(
    void *context, const void *data, size_t size,
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE])
{
    (void)context;

    if (size > INFINOS_FILESYSTEM_OBJECT_STORE_STAGING_SIZE ||
        (size != 0U && data == NULL)) {
        return INFINFS_INVALID;
    }

    const uint8_t *source = data;
    for (size_t i = 0; i < size; i++) {
        FS_OBJECT_STAGING[i] = source[i];
    }

    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_PUT);
    microkit_mr_set(2, size);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_OBJECT_STORE_PUT_RESPONSE_WORDS) {
        return INFINFS_STORAGE_ERROR;
    }

    uint32_t status = (uint32_t)microkit_mr_get(0);
    if (status != INFINOS_OBJECT_STORE_STATUS_OK) {
        return status == INFINOS_OBJECT_STORE_STATUS_CAPACITY
            ? INFINFS_NO_SPACE : INFINFS_STORAGE_ERROR;
    }

    uint64_t words[4];
    for (size_t i = 0; i < 4U; i++) {
        words[i] = microkit_mr_get((seL4_Uint8)(i + 1U));
    }

    words_to_id(words, object_id);
    return INFINFS_OK;
}

static infinfs_status_t object_store_get(
    void *context, uint64_t lease_id,
    const uint8_t object_id[INFINFS_OBJECT_ID_SIZE],
    void *buffer, size_t capacity, size_t *size)
{
    (void)context;

    if (lease_id == 0U || object_id == NULL || size == NULL ||
        capacity > INFINOS_FILESYSTEM_OBJECT_STORE_STAGING_SIZE ||
        (capacity != 0U && buffer == NULL)) {
        return INFINFS_INVALID;
    }

    uint64_t words[4];
    id_to_words(object_id, words);

    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_GET);
    microkit_mr_set(2, lease_id);

    for (size_t i = 0; i < 4U; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), words[i]);
    }

    microkit_msginfo response = microkit_ppcall(
        INFINFS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_GET_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_OBJECT_STORE_GET_RESPONSE_WORDS) {
        return INFINFS_STORAGE_ERROR;
    }

    uint32_t status = (uint32_t)microkit_mr_get(0);

    if (status != INFINOS_OBJECT_STORE_STATUS_OK) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: Object Store GET failed, status=");

        switch (status) {
        case INFINOS_OBJECT_STORE_STATUS_NOT_FOUND:
            microkit_dbg_puts("NOT_FOUND\\n");
            break;
        case INFINOS_OBJECT_STORE_STATUS_INTEGRITY:
            microkit_dbg_puts("INTEGRITY\\n");
            break;
        case INFINOS_OBJECT_STORE_STATUS_DENIED:
            microkit_dbg_puts("DENIED\\n");
            break;
        case INFINOS_OBJECT_STORE_STATUS_IO:
            microkit_dbg_puts("IO\\n");
            break;
        default:
            microkit_dbg_puts("OTHER\\n");
            break;
        }

        return INFINFS_STORAGE_ERROR;
    }

    size_t actual_size = (size_t)microkit_mr_get(1);
    if (actual_size > capacity ||
        actual_size > INFINOS_FILESYSTEM_OBJECT_STORE_STAGING_SIZE) {
        return INFINFS_BUFFER_SMALL;
    }

    uint8_t *destination = buffer;
    for (size_t i = 0; i < actual_size; i++) {
        destination[i] = FS_OBJECT_STAGING[i];
    }

    *size = actual_size;
    return INFINFS_OK;
}

static const infinfs_storage_backend_t storage_backend = {
    .context = NULL,
    .put = object_store_put,
    .get = object_store_get
};

/* Copy a length-delimited path from Control staging into private memory. */
static int copy_path(
    const uint8_t *source, size_t length,
    char destination[INFINFS_PATH_MAX])
{
    if (source == NULL || length == 0U ||
        length >= INFINFS_PATH_MAX ||
        length > INFINFS_CONTROL_STAGING_SIZE) {
        return 0;
    }

    for (size_t i = 0; i < length; i++) {
        if (source[i] == 0U) {
            return 0;
        }
        destination[i] = (char)source[i];
    }

    destination[length] = '\0';
    return 1;
}

/* READ carries its path as a NUL-terminated string in Control staging. */
static int copy_staged_path(
    char destination[INFINFS_PATH_MAX], size_t *path_length)
{
    for (size_t i = 0; i < INFINFS_PATH_MAX; i++) {
        uint8_t c = FS_CONTROL_STAGING[i];
        if (c == 0U) {
            if (i == 0U) {
                return 0;
            }
            destination[i] = '\0';
            *path_length = i;
            return 1;
        }
        destination[i] = (char)c;
    }

    return 0;
}

static microkit_msginfo handle_lookup(const char *path)
{
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE];
    size_t size = 0U;

    infinfs_status_t status = infinfs_lookup(path, object_id, &size);

    microkit_mr_set(0, protocol_status(status));
    microkit_mr_set(1, size);

    if (status == INFINFS_OK) {
        uint64_t words[4];
        id_to_words(object_id, words);
        for (size_t i = 0; i < 4U; i++) {
            microkit_mr_set((seL4_Uint8)(i + 2U), words[i]);
        }
    } else {
        for (size_t i = 0; i < 4U; i++) {
            microkit_mr_set((seL4_Uint8)(i + 2U), 0U);
        }
    }

    return microkit_msginfo_new(0, INFINFS_LOOKUP_RESPONSE_WORDS);
}

static microkit_msginfo handle_list(const char *path)
{
    infinfs_entry_t entries[INFINFS_MAX_ENTRIES];
    size_t count = 0U;

    infinfs_status_t status = infinfs_list(
        path, entries, INFINFS_MAX_ENTRIES, &count);

    if (status == INFINFS_OK) {
        size_t bytes = count * sizeof(infinfs_entry_t);

        if (bytes > INFINFS_CONTROL_STAGING_SIZE) {
            return respond(INFINFS_STATUS_BUFFER_SMALL, (uint32_t)count);
        }

        const uint8_t *source = (const uint8_t *)entries;
        for (size_t i = 0; i < bytes; i++) {
            FS_CONTROL_STAGING[i] = source[i];
        }
    }

    return respond(protocol_status(status), (uint32_t)count);
}

static microkit_msginfo handle_filesystem_stats(void)
{
    microkit_mr_set(0, INFINOS_STORAGE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_STORAGE_OP_GET_INFO);
    microkit_mr_set(2, 0U);

    microkit_msginfo storage_response = microkit_ppcall(
        INFINOS_STORAGE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_STORAGE_MSG,
            INFINOS_STORAGE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(storage_response) != 0 ||
        microkit_msginfo_get_count(storage_response) !=
            INFINOS_STORAGE_INFO_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_STORAGE_STATUS_OK) {
        return respond(INFINFS_STATUS_DENIED, 0U);
    }

    uint32_t capacity_low = (uint32_t)microkit_mr_get(1);
    uint32_t capacity_high = (uint32_t)microkit_mr_get(2);
    uint32_t device_ready = (uint32_t)microkit_mr_get(3);

    if (infinfs_snapshot(filesystem_stats_snapshot) != INFINFS_OK) {
        return respond(INFINFS_STATUS_DENIED, 0U);
    }

    uint32_t used_nodes = 0U;
    for (uint32_t i = 0U; i < INFINFS_MAX_NODES; i++) {
        if (filesystem_stats_snapshot[i].state != 0U) {
            used_nodes++;
        }
    }

    microkit_mr_set(0, INFINFS_STATUS_OK);
    microkit_mr_set(1, filesystem_disk_mounted ? 1U : 0U);
    microkit_mr_set(2, device_ready);
    microkit_mr_set(3, capacity_low);
    microkit_mr_set(4, capacity_high);
    microkit_mr_set(5, INFINOS_STORAGE_SECTOR_SIZE);
    microkit_mr_set(6, used_nodes);
    microkit_mr_set(7, INFINFS_MAX_NODES);

    return microkit_msginfo_new(
        0, INFINFS_STATS_RESPONSE_WORDS);
}

void init(void)
{
    infinfs_set_storage_backend(&storage_backend);
    infinfs_init();

    infinfs_status_t mount_status = infinfs_disk_mount(&disk_io);
    filesystem_disk_mounted = (mount_status == INFINFS_OK);

    if (mount_status == INFINFS_OK) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: disk metadata recovered\n");
    } else if (mount_status == INFINFS_INVALID) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: no valid disk volume; "
            "using volatile filesystem\n");
    } else {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: disk mount I/O failure; "
            "using volatile filesystem\n");
    }

    microkit_dbg_puts("INFINOS|FILESYSTEM: service ready\n");
}

microkit_msginfo protected(microkit_channel ch, microkit_msginfo msginfo)
{
    if (ch != INFINFS_CONTROL_ENDPOINT) {
        return respond(INFINFS_STATUS_DENIED, 0U);
    }

    if (microkit_msginfo_get_label(msginfo) != INFINFS_MSG) {
        return respond(INFINFS_STATUS_INVALID, 0U);
    }

    seL4_Word count = microkit_msginfo_get_count(msginfo);
    if (count < 2U) {
        return respond(INFINFS_STATUS_INVALID, 0U);
    }

    uint32_t version = (uint32_t)microkit_mr_get(0);
    uint32_t operation = (uint32_t)microkit_mr_get(1);

    if (version != INFINFS_PROTOCOL_VERSION) {
        return respond(INFINFS_STATUS_INVALID, 0U);
    }

    if (operation == INFINFS_OP_STATS) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }
        return handle_filesystem_stats();
    }

    if (operation == INFINFS_OP_INIT) {
        if (count != INFINFS_INIT_REQUEST_WORDS) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }
        if (!storage_smoke_test()) {
            return respond(INFINFS_STATUS_DENIED, 0U);
        }
        return respond(INFINFS_STATUS_OK, 0U);
    }

    if (operation == INFINFS_OP_READ) {
        if (count != INFINFS_READ_REQUEST_WORDS) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        char path[INFINFS_PATH_MAX];
        size_t path_length = 0U;
        if (!copy_staged_path(path, &path_length)) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }
        (void)path_length;

        uint64_t lease_id = (uint64_t)microkit_mr_get(2);

        uint64_t words[4];
        for (size_t i = 0; i < 4U; i++) {
            words[i] = microkit_mr_get((seL4_Uint8)(i + 3U));
        }

        uint8_t expected_id[INFINFS_OBJECT_ID_SIZE];
        words_to_id(words, expected_id);

        size_t size = 0U;
        infinfs_status_t status = infinfs_read_authorized(
            path, lease_id, expected_id,
            FS_CONTROL_STAGING, INFINFS_CONTROL_STAGING_SIZE, &size);

        return respond(protocol_status(status), (uint32_t)size);
    }

    if (operation == INFINFS_OP_LOOKUP ||
        operation == INFINFS_OP_LIST ||
        operation == INFINFS_OP_MKDIR ||
        operation == INFINFS_OP_CREATE ||
        operation == INFINFS_OP_REMOVE ||
        operation == INFINFS_OP_RMDIR) {

        if (count != INFINFS_PATH_REQUEST_WORDS) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        size_t path_length = (size_t)microkit_mr_get(2);
        char path[INFINFS_PATH_MAX];

        if (!copy_path(FS_CONTROL_STAGING, path_length, path)) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        if (operation == INFINFS_OP_LOOKUP) {
            return handle_lookup(path);
        }
        if (operation == INFINFS_OP_LIST) {
            return handle_list(path);
        }
        infinfs_status_t status = filesystem_mutation_begin();
        if (status != INFINFS_OK) {
            return respond(protocol_status(status), 0U);
        }

        if (operation == INFINFS_OP_MKDIR) {
            status = infinfs_mkdir(path);
        } else if (operation == INFINFS_OP_CREATE) {
            status = infinfs_create(path);
        } else if (operation == INFINFS_OP_REMOVE) {
            status = infinfs_remove(path);
        } else {
            status = infinfs_rmdir(path);
        }

        status = filesystem_mutation_finish(status);
        return respond(protocol_status(status), 0U);
    }

    if (operation == INFINFS_OP_WRITE) {
        if (count != INFINFS_WRITE_REQUEST_WORDS) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        size_t path_length = (size_t)microkit_mr_get(2);
        size_t data_length = (size_t)microkit_mr_get(3);

        if (path_length == 0U ||
            path_length >= INFINFS_PATH_MAX ||
            data_length > INFINFS_MAX_FILE_SIZE ||
            path_length > INFINFS_CONTROL_STAGING_SIZE ||
            data_length > INFINFS_CONTROL_STAGING_SIZE - path_length) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        char path[INFINFS_PATH_MAX];
        if (!copy_path(FS_CONTROL_STAGING, path_length, path)) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        infinfs_status_t status = filesystem_mutation_begin();
        if (status != INFINFS_OK) {
            return respond(protocol_status(status), 0U);
        }

        status = infinfs_write(
            path, FS_CONTROL_STAGING + path_length, data_length);

        status = filesystem_mutation_finish(status);

        return respond(
            protocol_status(status),
            status == INFINFS_OK ? (uint32_t)data_length : 0U);
    }

    return respond(INFINFS_STATUS_INVALID, 0U);
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|FILESYSTEM: unexpected notification\n");
}
