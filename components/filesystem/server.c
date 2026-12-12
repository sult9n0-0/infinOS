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
#include "disk_formatter.h"
#include "disk_commit.h"

#define FS_CONTROL_STAGING \
    ((uint8_t *)(uintptr_t)INFINFS_CONTROL_STAGING_ADDRESS)

static uint32_t filesystem_last_save_object_ms;
static uint32_t filesystem_last_save_snapshot_ms;
static uint32_t filesystem_last_save_commit_ms;
static uint32_t filesystem_last_save_gc_ms;
static uint32_t filesystem_last_save_gc_verify_ms;
static uint32_t filesystem_last_save_gc_scan_remove_ms;

#define FS_OBJECT_STAGING \
    ((uint8_t *)(uintptr_t)INFINFS_OBJECT_STORE_STAGING_ADDRESS)

#define FS_STORAGE_STAGING \
    ((uint8_t *)(uintptr_t)INFINOS_STORAGE_STAGING_ADDRESS)

/* Permit efficient word copies without violating strict aliasing. */
typedef uint64_t fs_copy_word_t __attribute__((__may_alias__));


static uint64_t fs_perf_ipc_ticks;
static uint64_t fs_perf_copy_ticks;
static uint64_t fs_perf_read_bytes;
static int fs_perf_reported;

static uint64_t fs_perf_ticks(void)
{
    uint64_t ticks;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(ticks));
    return ticks;
}

static uint32_t fs_perf_ms(uint64_t ticks)
{
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    return frequency == 0U
        ? 0U
        : (uint32_t)((ticks * 1000ULL) / frequency);
}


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

    uint32_t label = microkit_msginfo_get_label(response);
    uint32_t count = microkit_msginfo_get_count(response);
    uint32_t status = (uint32_t)microkit_mr_get(0);
    uint32_t bytes = (uint32_t)microkit_mr_get(1);

    if (label != 0 ||
        count != INFINOS_STORAGE_RESPONSE_WORDS ||
        status != INFINOS_STORAGE_STATUS_OK ||
        bytes != INFINOS_STORAGE_SECTOR_SIZE) {

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: sector transfer failed op=");
        microkit_dbg_put32(operation);
        microkit_dbg_puts(" sector=");
        microkit_dbg_put32(sector);
        microkit_dbg_puts(" label=");
        microkit_dbg_put32(label);
        microkit_dbg_puts(" words=");
        microkit_dbg_put32(count);
        microkit_dbg_puts(" status=");
        microkit_dbg_put32(status);
        microkit_dbg_puts(" bytes=");
        microkit_dbg_put32(bytes);
        microkit_dbg_puts("\n");

        return 0;
    }

    return 1;
}

static int storage_set_write_mode(uint32_t mode)
{
    microkit_mr_set(0, INFINOS_STORAGE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_STORAGE_OP_SET_WRITE_MODE);
    microkit_mr_set(2, mode);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_STORAGE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_STORAGE_MSG,
            INFINOS_STORAGE_REQUEST_WORDS));

    return microkit_msginfo_get_label(response) == 0 &&
           microkit_msginfo_get_count(response) ==
               INFINOS_STORAGE_RESPONSE_WORDS &&
           microkit_mr_get(0) == INFINOS_STORAGE_STATUS_OK &&
           microkit_mr_get(1) == mode;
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

#define FS_BOOT_FRAMEBUFFER \
    ((volatile uint32_t *)0x0C000000U)
#define FS_BOOT_BAR_X       180U
#define FS_BOOT_BAR_Y       420U
#define FS_BOOT_BAR_WIDTH   664U
#define FS_BOOT_BAR_HEIGHT  18U
#define FS_BOOT_BAR_COLOR   0x0058C8F0U

static infinfs_disk_progress_phase_t disk_boot_phase;
static uint32_t disk_boot_bar_width;

static void filesystem_boot_draw_digit(
    uint32_t x, uint32_t y, uint32_t digit, uint32_t color)
{
    static const uint8_t segments[10] = {
        0x3FU, 0x06U, 0x5BU, 0x4FU, 0x66U,
        0x6DU, 0x7DU, 0x07U, 0x7FU, 0x6FU
    };

    if (digit > 9U) {
        return;
    }

    uint8_t mask = segments[digit];
    volatile uint32_t *pixels = FS_BOOT_FRAMEBUFFER;

    if (mask & 0x01U)
        for (uint32_t dy = 0; dy < 3U; dy++)
            for (uint32_t dx = 3U; dx < 13U; dx++)
                pixels[(y + dy) * 1024U + x + dx] = color;

    if (mask & 0x02U)
        for (uint32_t dy = 3U; dy < 12U; dy++)
            for (uint32_t dx = 12U; dx < 15U; dx++)
                pixels[(y + dy) * 1024U + x + dx] = color;

    if (mask & 0x04U)
        for (uint32_t dy = 12U; dy < 21U; dy++)
            for (uint32_t dx = 12U; dx < 15U; dx++)
                pixels[(y + dy) * 1024U + x + dx] = color;

    if (mask & 0x08U)
        for (uint32_t dy = 21U; dy < 24U; dy++)
            for (uint32_t dx = 3U; dx < 13U; dx++)
                pixels[(y + dy) * 1024U + x + dx] = color;

    if (mask & 0x10U)
        for (uint32_t dy = 12U; dy < 21U; dy++)
            for (uint32_t dx = 0U; dx < 3U; dx++)
                pixels[(y + dy) * 1024U + x + dx] = color;

    if (mask & 0x20U)
        for (uint32_t dy = 3U; dy < 12U; dy++)
            for (uint32_t dx = 0U; dx < 3U; dx++)
                pixels[(y + dy) * 1024U + x + dx] = color;

    if (mask & 0x40U)
        for (uint32_t dy = 11U; dy < 14U; dy++)
            for (uint32_t dx = 3U; dx < 13U; dx++)
                pixels[(y + dy) * 1024U + x + dx] = color;
}

static void filesystem_boot_draw_number(
    uint32_t x, uint32_t y, uint32_t value, uint32_t color)
{
    uint32_t divisor = 100000U;

    for (uint32_t i = 0U; i < 6U; i++) {
        filesystem_boot_draw_digit(
            x + i * 20U, y, (value / divisor) % 10U, color);
        divisor /= 10U;
    }
}

static void filesystem_boot_progress(
    void *context,
    infinfs_disk_progress_phase_t phase,
    uint32_t completed,
    uint32_t total)
{
    (void)context;

    if (total == 0U) {
        return;
    }

    uint32_t target_width =
        (uint32_t)(((uint64_t)completed * FS_BOOT_BAR_WIDTH) / total);

    if (target_width > FS_BOOT_BAR_WIDTH) {
        target_width = FS_BOOT_BAR_WIDTH;
    }

    if (phase != disk_boot_phase) {
        disk_boot_phase = phase;
        disk_boot_bar_width = 0U;

        volatile uint32_t *pixels = FS_BOOT_FRAMEBUFFER;
        for (uint32_t y = FS_BOOT_BAR_Y;
             y < FS_BOOT_BAR_Y + FS_BOOT_BAR_HEIGHT; y++) {
            for (uint32_t x = FS_BOOT_BAR_X;
                 x < FS_BOOT_BAR_X + FS_BOOT_BAR_WIDTH; x++) {
                pixels[y * 1024U + x] = 0x00304050U;
            }
        }
    }

    if (target_width > disk_boot_bar_width) {
        volatile uint32_t *pixels = FS_BOOT_FRAMEBUFFER;

        for (uint32_t y = FS_BOOT_BAR_Y;
             y < FS_BOOT_BAR_Y + FS_BOOT_BAR_HEIGHT; y++) {
            for (uint32_t x = FS_BOOT_BAR_X + disk_boot_bar_width;
                 x < FS_BOOT_BAR_X + target_width; x++) {
                pixels[y * 1024U + x] = FS_BOOT_BAR_COLOR;
            }
        }

        disk_boot_bar_width = target_width;
    }

    /* Show the exact completed and total units for this phase. */
    filesystem_boot_draw_number(300U, 470U, completed, 0x00FFFFFFU);
    filesystem_boot_draw_number(500U, 470U, total, 0x00FFFFFFU);

    __asm__ volatile("dsb sy" ::: "memory");
}

static int storage_disk_read_many(
    void *context,
    uint32_t first_sector,
    uint32_t sector_count,
    uint8_t *buffer)
{
    (void)context;

    if (buffer == NULL ||
        sector_count == 0U ||
        sector_count > INFINFS_DISK_MAX_READ_SECTORS) {
        return 0;
    }

    microkit_mr_set(0, INFINOS_STORAGE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_STORAGE_OP_READ_SECTORS);
    microkit_mr_set(2, first_sector);
    microkit_mr_set(3, sector_count);

    uint64_t ipc_start = fs_perf_ticks();

    microkit_msginfo response = microkit_ppcall(
        INFINOS_STORAGE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_STORAGE_MSG,
            INFINOS_STORAGE_READ_MANY_REQUEST_WORDS));

    fs_perf_ipc_ticks += fs_perf_ticks() - ipc_start;

    uint32_t expected_bytes =
        sector_count * INFINOS_STORAGE_SECTOR_SIZE;

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_STORAGE_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_STORAGE_STATUS_OK ||
        microkit_mr_get(1) != expected_bytes) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: batch IPC response invalid; label=");
        microkit_dbg_put32(microkit_msginfo_get_label(response));
        microkit_dbg_puts(" words=");
        microkit_dbg_put32(microkit_msginfo_get_count(response));
        microkit_dbg_puts(" status=");
        microkit_dbg_put32((uint32_t)microkit_mr_get(0));
        microkit_dbg_puts(" bytes=");
        microkit_dbg_put32((uint32_t)microkit_mr_get(1));
        microkit_dbg_puts(" expected=");
        microkit_dbg_put32(expected_bytes);
        microkit_dbg_puts("\n");
        return 0;
    }

    if (buffer != FS_STORAGE_STAGING) {
        uint64_t copy_start = fs_perf_ticks();
        uint32_t i = 0U;

        /* Preserve the copy path for callers using a private buffer. */
        while (i < expected_bytes &&
               (((uintptr_t)(buffer + i) & 7U) != 0U)) {
            buffer[i] = FS_STORAGE_STAGING[i];
            i++;
        }

        const fs_copy_word_t *source_words =
            (const fs_copy_word_t *)(const void *)(FS_STORAGE_STAGING + i);
        fs_copy_word_t *destination_words =
            (fs_copy_word_t *)(void *)(buffer + i);

        uint32_t word_count =
            (expected_bytes - i) / sizeof(fs_copy_word_t);

        for (uint32_t word = 0U; word < word_count; word++) {
            destination_words[word] = source_words[word];
        }

        i += word_count * sizeof(fs_copy_word_t);

        for (; i < expected_bytes; i++) {
            buffer[i] = FS_STORAGE_STAGING[i];
        }

        fs_perf_copy_ticks += fs_perf_ticks() - copy_start;
    }
    fs_perf_read_bytes += expected_bytes;

    if (!fs_perf_reported &&
        fs_perf_read_bytes >= 256ULL * 1024ULL * 1024ULL) {
        fs_perf_reported = 1;
        microkit_dbg_puts("INFINOS|PERF: FS IPC ms=");
        microkit_dbg_put32(fs_perf_ms(fs_perf_ipc_ticks));
        microkit_dbg_puts(" staging copy ms=");
        microkit_dbg_put32(fs_perf_ms(fs_perf_copy_ticks));
        microkit_dbg_puts(" bytes=");
        microkit_dbg_put32((uint32_t)fs_perf_read_bytes);
        microkit_dbg_puts("\n");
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

static int storage_disk_write_many(
    void *context,
    uint32_t first_sector,
    uint32_t sector_count,
    const uint8_t *buffer)
{
    (void)context;

    if (buffer == NULL ||
        sector_count == 0U ||
        sector_count > INFINFS_DISK_MAX_READ_SECTORS) {
        return 0;
    }

    uint32_t expected_bytes =
        sector_count * INFINOS_STORAGE_SECTOR_SIZE;

    if (buffer != FS_STORAGE_STAGING) {
        for (uint32_t i = 0U; i < expected_bytes; i++) {
            FS_STORAGE_STAGING[i] = buffer[i];
        }
    }

    microkit_mr_set(0, INFINOS_STORAGE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_STORAGE_OP_WRITE_SECTORS);
    microkit_mr_set(2, first_sector);
    microkit_mr_set(3, sector_count);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_STORAGE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_STORAGE_MSG,
            INFINOS_STORAGE_READ_MANY_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_STORAGE_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_STORAGE_STATUS_OK ||
        microkit_mr_get(1) != expected_bytes) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: batch write failed; sector=");
        microkit_dbg_put32(first_sector);
        microkit_dbg_puts(" count=");
        microkit_dbg_put32(sector_count);
        microkit_dbg_puts("\n");
        return 0;
    }

    return 1;
}


static const infinfs_disk_io_t disk_io = {
    .context = NULL,
    .read = storage_disk_read,
    .write = storage_disk_write,
    .read_many = storage_disk_read_many,
    .batch_buffer = FS_STORAGE_STAGING,
    .progress = filesystem_boot_progress,
    .write_many = storage_disk_write_many
};


static int storage_device_info(uint64_t *capacity_sectors, int *ready)
{
    if (capacity_sectors == NULL || ready == NULL) {
        return 0;
    }

    microkit_mr_set(0, INFINOS_STORAGE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_STORAGE_OP_GET_INFO);
    microkit_mr_set(2, 0U);

    microkit_dbg_puts("INFINOS|FILESYSTEM: sending storage GET_INFO\n");
    microkit_msginfo response = microkit_ppcall(
        INFINOS_STORAGE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_STORAGE_MSG,
            INFINOS_STORAGE_REQUEST_WORDS));
    microkit_dbg_puts("INFINOS|FILESYSTEM: storage GET_INFO returned\n");

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_STORAGE_INFO_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_STORAGE_STATUS_OK) {
        return 0;
    }

    uint32_t low = (uint32_t)microkit_mr_get(1);
    uint32_t high = (uint32_t)microkit_mr_get(2);

    *capacity_sectors = ((uint64_t)high << 32) | low;
    *ready = microkit_mr_get(3) == 1U;

    return 1;
}

static int filesystem_disk_mounted;
static uint32_t filesystem_recovery_state =
    INFINFS_RECOVERY_UNAVAILABLE;
static int filesystem_disk_format_capable;
static infinfs_disk_wipe_context_t filesystem_recovery_wipe;
static int filesystem_recovery_transaction_active;
static infinfs_restore_node_t filesystem_stats_snapshot[INFINFS_MAX_NODES];

static infinfs_restore_node_t metadata_before[INFINFS_MAX_NODES];
static infinfs_restore_node_t metadata_after[INFINFS_MAX_NODES];

static infinfs_status_t object_store_collect(void);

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

    uint64_t start = fs_perf_ticks();
    filesystem_last_save_snapshot_ms = 0U;
    filesystem_last_save_commit_ms = 0U;
    filesystem_last_save_gc_ms = 0U;
    filesystem_last_save_gc_verify_ms = 0U;
    filesystem_last_save_gc_scan_remove_ms = 0U;

    if (infinfs_snapshot(metadata_after) != INFINFS_OK) {
        (void)infinfs_restore(metadata_before);
        return INFINFS_STORAGE_ERROR;
    }

    uint64_t snapshot_end = fs_perf_ticks();
    filesystem_last_save_snapshot_ms =
        fs_perf_ms(snapshot_end - start);

    if (infinfs_disk_commit(&disk_io, metadata_after) != INFINFS_OK) {
        (void)infinfs_restore(metadata_before);
        return INFINFS_STORAGE_ERROR;
    }

    uint64_t commit_end = fs_perf_ticks();
    filesystem_last_save_commit_ms =
        fs_perf_ms(commit_end - snapshot_end);

    microkit_dbg_puts("INFINOS|SAVE_PERF: snapshot_ms=");
    microkit_dbg_put32(fs_perf_ms(snapshot_end - start));
    microkit_dbg_puts(" commit_ms=");
    microkit_dbg_put32(fs_perf_ms(commit_end - snapshot_end));
    microkit_dbg_puts(" gc_ms=0\n");

    return INFINFS_OK;
}

static int storage_smoke_test(void)
{
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE];

    microkit_dbg_puts(
        "INFINOS|STORAGE_TEST: checking sector read\n");

    if (!infinfs_disk_read(&disk_io, 0U, sector)) {
        microkit_dbg_puts(
            "INFINOS|STORAGE_TEST: FAIL: sector read\n");
        return 0;
    }

    microkit_dbg_puts(
        "INFINOS|STORAGE_TEST: PASS: sector read successful\n");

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

    if (microkit_msginfo_get_label(response) != 0) {
        return INFINFS_STORAGE_ERROR;
    }

    seL4_Uint8 response_count = microkit_msginfo_get_count(response);

    if (response_count == 2U) {
        uint32_t protocol_status = (uint32_t)microkit_mr_get(0);

        switch (protocol_status) {
        case INFINOS_OBJECT_STORE_STATUS_INVALID:
            return INFINFS_INVALID;

        case INFINOS_OBJECT_STORE_STATUS_CAPACITY:
            return INFINFS_NO_SPACE;

        case INFINOS_OBJECT_STORE_STATUS_INTEGRITY:
        case INFINOS_OBJECT_STORE_STATUS_IO:
        case INFINOS_OBJECT_STORE_STATUS_DENIED:
        default:
            return INFINFS_STORAGE_ERROR;
        }
    }

    if (response_count != INFINOS_OBJECT_STORE_PUT_RESPONSE_WORDS) {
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
            microkit_dbg_puts("NOT_FOUND\n");
            break;
        case INFINOS_OBJECT_STORE_STATUS_INTEGRITY:
            microkit_dbg_puts("INTEGRITY\n");
            break;
        case INFINOS_OBJECT_STORE_STATUS_DENIED:
            microkit_dbg_puts("DENIED\n");
            break;
        case INFINOS_OBJECT_STORE_STATUS_IO:
            microkit_dbg_puts("IO\n");
            break;
        default:
            microkit_dbg_puts("OTHER\n");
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

static infinfs_status_t object_store_collect(void)
{
    uint8_t live_ids[INFINFS_MAX_NODES][INFINFS_OBJECT_ID_SIZE];
    size_t live_count = 0U;

    if (infinfs_collect_object_ids(live_ids, &live_count) != INFINFS_OK ||
        live_count > INFINFS_MAX_NODES) {
        return INFINFS_STORAGE_ERROR;
    }

    for (size_t i = 0; i < live_count; ++i) {
        for (size_t j = 0; j < INFINFS_OBJECT_ID_SIZE; ++j) {
            FS_OBJECT_STAGING[
                i * INFINFS_OBJECT_ID_SIZE + j] = live_ids[i][j];
        }
    }

    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_GC);
    microkit_mr_set(2, live_count);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_GC_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_OBJECT_STORE_GC_RESPONSE_WORDS ||
        (uint32_t)microkit_mr_get(0) !=
            INFINOS_OBJECT_STORE_STATUS_OK) {
        return INFINFS_STORAGE_ERROR;
    }

    filesystem_last_save_gc_verify_ms =
        (uint32_t)microkit_mr_get(1);
    filesystem_last_save_gc_scan_remove_ms =
        (uint32_t)microkit_mr_get(2);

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
    microkit_dbg_puts("INFINOS|FILESYSTEM: init entered\n");
    uint64_t capacity_sectors = 0U;
    int device_ready = 0;

    infinfs_set_storage_backend(&storage_backend);
    infinfs_init();

    filesystem_disk_mounted = 0;
    filesystem_disk_format_capable = 0;
    filesystem_recovery_transaction_active = 0;
    filesystem_recovery_wipe = (infinfs_disk_wipe_context_t){0};

    /*
     * Establish read-only protection before probing the physical disk.
     */
    if (!storage_set_write_mode(
            INFINOS_STORAGE_WRITE_MODE_READ_ONLY)) {
        filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: could not establish read-only storage\n");
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: using volatile filesystem\n");
        microkit_dbg_puts("INFINOS|FILESYSTEM: service ready\n");
        return;
    }

    microkit_dbg_puts("INFINOS|FILESYSTEM: querying storage device\n");
    if (!storage_device_info(&capacity_sectors, &device_ready) ||
        !device_ready) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: storage device unavailable\n");
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: using volatile filesystem\n");
        microkit_dbg_puts("INFINOS|FILESYSTEM: service ready\n");
        return;
    }

    if (capacity_sectors != INFINFS_DISK_TOTAL_SECTORS) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: unsupported disk capacity\n");
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: disk left unchanged\n");
        microkit_dbg_puts("INFINOS|FILESYSTEM: service ready\n");
        return;
    }

    filesystem_disk_format_capable = 1;

    microkit_dbg_puts(
        "INFINOS|FILESYSTEM: starting disk probe\n");

    infinfs_disk_probe_result_t probe = infinfs_disk_probe(&disk_io);
    if (probe == INFINFS_DISK_PROBE_FORMATTED) {
        microkit_dbg_puts("INFINOS|FILESYSTEM: probe result FORMATTED\n");
    } else if (probe == INFINFS_DISK_PROBE_BLANK_CANDIDATE) {
        microkit_dbg_puts("INFINOS|FILESYSTEM: probe result BLANK_CANDIDATE\n");
    } else if (probe == INFINFS_DISK_PROBE_CORRUPT) {
        microkit_dbg_puts("INFINOS|FILESYSTEM: probe result CORRUPT\n");
    } else {
        microkit_dbg_puts("INFINOS|FILESYSTEM: probe result IO_ERROR_OR_UNKNOWN\n");
    }


    microkit_dbg_puts(
        "INFINOS|FILESYSTEM: disk probe returned\n");

    if (probe == INFINFS_DISK_PROBE_FORMATTED) {
        /*
         * Probe has successfully mounted and validated the existing
         * filesystem. Only now authorize normal persistent writes.
         */
        if (storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_NORMAL)) {
            filesystem_disk_mounted = 1;
            filesystem_recovery_state = INFINFS_RECOVERY_NORMAL;
            microkit_dbg_puts(
                "INFINOS|FILESYSTEM: healthy InfinOS volume recovered\n");
        } else {
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
            microkit_dbg_puts(
                "INFINOS|FILESYSTEM: could not authorize normal writes\n");
            (void)storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_READ_ONLY);
        }
    } else if (probe == INFINFS_DISK_PROBE_BLANK_CANDIDATE) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: blank superblock; verifying disk\n");

        /*
         * Permit filesystem writes only. Storage continues to deny
         * Object Store writes throughout formatting.
         */
        if (!storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_FORMAT)) {
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
            microkit_dbg_puts(
                "INFINOS|FILESYSTEM: format authorization failed\n");
        } else {
            microkit_dbg_puts(
                "INFINOS|FILESYSTEM: formatting blank disk\n");

            if (!infinfs_disk_format_volume(&disk_io)) {
                filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
                microkit_dbg_puts(
                    "INFINOS|FILESYSTEM: automatic format failed\n");

                (void)storage_set_write_mode(
                    INFINOS_STORAGE_WRITE_MODE_READ_ONLY);
            } else {
                microkit_dbg_puts(
                    "INFINOS|FILESYSTEM: format completed; mounting\n");

                infinfs_status_t mount_status =
                    infinfs_disk_mount(&disk_io);

                if (mount_status == INFINFS_OK &&
                    storage_set_write_mode(
                        INFINOS_STORAGE_WRITE_MODE_NORMAL)) {
                    filesystem_disk_mounted = 1;
                    filesystem_recovery_state = INFINFS_RECOVERY_NORMAL;
                    microkit_dbg_puts(
                        "INFINOS|FILESYSTEM: new volume mounted\n");
                } else {
                    filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
                    microkit_dbg_puts(
                        "INFINOS|FILESYSTEM: mount or write authorization failed\n");

                    (void)storage_set_write_mode(
                        INFINOS_STORAGE_WRITE_MODE_READ_ONLY);
                }
            }
        }
    } else if (probe == INFINFS_DISK_PROBE_CORRUPT) {
        filesystem_recovery_state = INFINFS_RECOVERY_CORRUPT;
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: WARNING: disk is corrupt or incomplete\n");
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: disk NOT formatted; data preserved\n");
    } else {
        filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: disk probe I/O failure\n");
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: disk NOT formatted\n");
    }

    if (!filesystem_disk_mounted) {
        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: using volatile filesystem\n");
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

    if (operation == INFINFS_OP_PERF_STATUS) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        microkit_mr_set(0, INFINFS_STATUS_OK);
        microkit_mr_set(1, filesystem_last_save_object_ms);
        microkit_mr_set(2, filesystem_last_save_snapshot_ms);
        microkit_mr_set(3, filesystem_last_save_commit_ms);
        microkit_mr_set(4, filesystem_last_save_gc_ms);
        microkit_mr_set(5, filesystem_last_save_gc_verify_ms);
        microkit_mr_set(6, filesystem_last_save_gc_scan_remove_ms);

        return microkit_msginfo_new(
            0, INFINFS_PERF_RESPONSE_WORDS);
    }

    if (operation == INFINFS_OP_STATS) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }
        return handle_filesystem_stats();
    }

    if (operation == INFINFS_OP_RECOVERY_STATUS) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        microkit_mr_set(0, INFINFS_STATUS_OK);
        microkit_mr_set(1, filesystem_recovery_state);
        microkit_mr_set(2, filesystem_disk_mounted ? 1U : 0U);
        microkit_mr_set(3, INFINFS_RECOVERY_RESPONSE_WORDS);

        return microkit_msginfo_new(
            0, INFINFS_RECOVERY_RESPONSE_WORDS);
    }

    if (operation == INFINFS_OP_RECOVERY_BEGIN) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        if (!filesystem_disk_format_capable ||
            filesystem_disk_mounted ||
            filesystem_recovery_state != INFINFS_RECOVERY_CORRUPT ||
            filesystem_recovery_transaction_active) {
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        if (!storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_FORMAT)) {
            (void)storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_READ_ONLY);
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        if (!infinfs_disk_wipe_begin(
                &filesystem_recovery_wipe, &disk_io)) {
            (void)storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_READ_ONLY);
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        filesystem_recovery_transaction_active = 1;

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: incremental recovery started\n");

        return respond(INFINFS_STATUS_OK, 0U);
    }

    if (operation == INFINFS_OP_RECOVERY_STEP) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        if (!filesystem_recovery_transaction_active ||
            filesystem_recovery_state != INFINFS_RECOVERY_CORRUPT) {
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        infinfs_disk_wipe_result_t result =
            infinfs_disk_wipe_step(&filesystem_recovery_wipe, 1U);

        if (result == INFINFS_DISK_WIPE_ERROR) {
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;

            if (storage_set_write_mode(
                    INFINOS_STORAGE_WRITE_MODE_READ_ONLY)) {
                filesystem_recovery_transaction_active = 0;
            }

            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        microkit_mr_set(0, INFINFS_STATUS_OK);
        microkit_mr_set(1, filesystem_recovery_wipe.next_sector);
        microkit_mr_set(2, filesystem_recovery_wipe.total_sectors);
        microkit_mr_set(3, INFINFS_RECOVERY_PROGRESS_WORDS);

        return microkit_msginfo_new(
            0, INFINFS_RECOVERY_PROGRESS_WORDS);
    }

    if (operation == INFINFS_OP_RECOVERY_ABORT) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        if (!filesystem_recovery_transaction_active) {
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        if (!storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_READ_ONLY)) {
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        filesystem_recovery_transaction_active = 0;
        filesystem_recovery_wipe.active = 0U;

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: recovery transaction aborted; disk read-only\n");

        return respond(INFINFS_STATUS_OK, 0U);
    }

    if (operation == INFINFS_OP_RECOVERY_FINISH) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        if (!filesystem_recovery_transaction_active ||
            filesystem_recovery_state != INFINFS_RECOVERY_CORRUPT ||
            filesystem_recovery_wipe.next_sector <
                filesystem_recovery_wipe.total_sectors) {
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        if (!infinfs_disk_wipe_finish(&filesystem_recovery_wipe)) {
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;

            if (storage_set_write_mode(
                    INFINOS_STORAGE_WRITE_MODE_READ_ONLY)) {
                filesystem_recovery_transaction_active = 0;
            }

            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        infinfs_status_t mount_status = infinfs_disk_mount(&disk_io);

        if (mount_status != INFINFS_OK ||
            !storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_NORMAL)) {
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;

            if (storage_set_write_mode(
                    INFINOS_STORAGE_WRITE_MODE_READ_ONLY)) {
                filesystem_recovery_transaction_active = 0;
            }

            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        filesystem_recovery_transaction_active = 0;
        filesystem_disk_mounted = 1;
        filesystem_recovery_state = INFINFS_RECOVERY_NORMAL;

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: incremental recovery completed\n");

        return respond(INFINFS_STATUS_OK, 0U);
    }

    if (operation == INFINFS_OP_RECOVERY_FORMAT) {
        if (count != 2U) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }

        if (!filesystem_disk_format_capable ||
            filesystem_disk_mounted ||
            filesystem_recovery_state != INFINFS_RECOVERY_CORRUPT) {
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: destructive recovery format requested\n");

        if (!storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_FORMAT)) {
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
            microkit_dbg_puts(
                "INFINOS|FILESYSTEM: recovery format authorization failed\n");
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        if (!infinfs_disk_wipe_and_format_volume(&disk_io)) {
            (void)storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_READ_ONLY);
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
            microkit_dbg_puts(
                "INFINOS|FILESYSTEM: destructive wipe or format failed\n");
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        infinfs_status_t mount_status = infinfs_disk_mount(&disk_io);

        if (mount_status != INFINFS_OK ||
            !storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_NORMAL)) {
            (void)storage_set_write_mode(
                INFINOS_STORAGE_WRITE_MODE_READ_ONLY);
            filesystem_recovery_state = INFINFS_RECOVERY_IO_ERROR;
            microkit_dbg_puts(
                "INFINOS|FILESYSTEM: recovery mount or authorization failed\n");
            return respond(INFINFS_STATUS_DENIED, 0U);
        }

        filesystem_disk_mounted = 1;
        filesystem_recovery_state = INFINFS_RECOVERY_NORMAL;

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: destructive recovery completed\n");

        return respond(INFINFS_STATUS_OK, 0U);
    }

    if (operation == INFINFS_OP_INIT) {
        if (count != INFINFS_INIT_REQUEST_WORDS) {
            return respond(INFINFS_STATUS_INVALID, 0U);
        }
        if (filesystem_recovery_state == INFINFS_RECOVERY_CORRUPT ||
            filesystem_recovery_state == INFINFS_RECOVERY_IO_ERROR) {
            return respond(INFINFS_STATUS_DENIED, 0U);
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

        microkit_dbg_puts("INFINOS|SAVE_PERF: WRITE_RECEIVED\n");
        filesystem_last_save_object_ms = 0U;
        filesystem_last_save_snapshot_ms = 0U;
        filesystem_last_save_commit_ms = 0U;
        filesystem_last_save_gc_ms = 0U;
        filesystem_last_save_gc_verify_ms = 0U;
        filesystem_last_save_gc_scan_remove_ms = 0U;

        infinfs_status_t status = filesystem_mutation_begin();
        if (status != INFINFS_OK) {
            return respond(protocol_status(status), 0U);
        }

        uint64_t object_start = fs_perf_ticks();

        status = infinfs_write(
            path, FS_CONTROL_STAGING + path_length, data_length);

        uint32_t object_ms = fs_perf_ms(fs_perf_ticks() - object_start);

        if (status == INFINFS_NO_SPACE && filesystem_disk_mounted) {
            /* Restore the old namespace before building the GC live set. */
            if (infinfs_restore(metadata_before) != INFINFS_OK) {
                status = INFINFS_STORAGE_ERROR;
            } else {
                filesystem_last_save_gc_verify_ms = 0U;
                filesystem_last_save_gc_scan_remove_ms = 0U;

                uint64_t gc_start = fs_perf_ticks();
                infinfs_status_t gc_status = object_store_collect();
                filesystem_last_save_gc_ms =
                    fs_perf_ms(fs_perf_ticks() - gc_start);

                if (gc_status != INFINFS_OK) {
                    status = INFINFS_STORAGE_ERROR;
                } else {
                    /* Retry exactly once with the original staged payload. */
                    uint64_t retry_start = fs_perf_ticks();
                    status = infinfs_write(
                        path, FS_CONTROL_STAGING + path_length,
                        data_length);
                    object_ms += fs_perf_ms(
                        fs_perf_ticks() - retry_start);
                }
            }
        }

        /* Do not leave a newly-created empty node after a failed write. */
        if (status != INFINFS_OK && filesystem_disk_mounted) {
            if (infinfs_restore(metadata_before) != INFINFS_OK) {
                status = INFINFS_STORAGE_ERROR;
            }
        }

        filesystem_last_save_object_ms = object_ms;

        microkit_dbg_puts("INFINOS|SAVE_PERF: object_ms=");
        microkit_dbg_put32(object_ms);
        microkit_dbg_puts("\n");

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: object write status=");
        microkit_dbg_put32((uint32_t)status);
        microkit_dbg_puts("\n");

        status = filesystem_mutation_finish(status);

        microkit_dbg_puts(
            "INFINOS|FILESYSTEM: commit status=");
        microkit_dbg_put32((uint32_t)status);
        microkit_dbg_puts("\n");

        return respond(
            protocol_status(status),
            status == INFINFS_OK ? (uint32_t)data_length :
                                   (uint32_t)status);
    }

    return respond(INFINFS_STATUS_INVALID, 0U);
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|FILESYSTEM: unexpected notification\n");
}
