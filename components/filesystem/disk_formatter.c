#include "disk_formatter.h"

#include "disk_format.h"
#include "disk_mount.h"

static _Alignas(8) uint8_t disk_scan_batch[
    INFINFS_DISK_MAX_READ_SECTORS * INFINFS_DISK_SECTOR_SIZE];

typedef uint64_t disk_scan_word_t
    __attribute__((__may_alias__));

static int sectors_are_zero(
    const uint8_t *buffer,
    uint32_t sector_count)
{
    uint32_t byte_count =
        sector_count * INFINFS_DISK_SECTOR_SIZE;
    uint32_t i = 0U;

    /* Handle any initial bytes needed to reach 8-byte alignment. */
    while (i < byte_count &&
           (((uintptr_t)(buffer + i) & 7U) != 0U)) {
        if (buffer[i] != 0U) {
            return 0;
        }
        i++;
    }

    const disk_scan_word_t *words =
        (const disk_scan_word_t *)(const void *)(buffer + i);
    uint32_t word_count =
        (byte_count - i) / sizeof(disk_scan_word_t);

    for (uint32_t word = 0U; word < word_count; word++) {
        if (words[word] != 0U) {
            return 0;
        }
    }

    i += word_count * sizeof(disk_scan_word_t);

    for (; i < byte_count; i++) {
        if (buffer[i] != 0U) {
            return 0;
        }
    }

    return 1;
}

static uint32_t next_batch_size(uint32_t remaining)
{
    return remaining < INFINFS_DISK_MAX_READ_SECTORS
        ? remaining
        : INFINFS_DISK_MAX_READ_SECTORS;
}


infinfs_disk_probe_result_t infinfs_disk_probe(
    const infinfs_disk_io_t *disk)
{
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE];
    infinfs_disk_superblock_t superblock;

    if (disk == 0 || disk->read == 0) {
        return INFINFS_DISK_PROBE_IO_ERROR;
    }

    if (!infinfs_disk_read(
            disk, INFINFS_DISK_SUPERBLOCK_SECTOR, sector)) {
        return INFINFS_DISK_PROBE_IO_ERROR;
    }

    if (sectors_are_zero(sector, 1U)) {
        /* The formatter must verify every sector before writing. */
        return INFINFS_DISK_PROBE_BLANK_CANDIDATE;
    }

    if (!infinfs_disk_superblock_decode(sector, &superblock) ||
        (!infinfs_disk_object_store_extension_validate(sector) &&
         !infinfs_disk_object_store_extension_v2_validate(sector))) {
        return INFINFS_DISK_PROBE_CORRUPT;
    }

    infinfs_status_t status = infinfs_disk_mount(disk);

    if (status == INFINFS_OK) {
        return INFINFS_DISK_PROBE_FORMATTED;
    }

    if (status == INFINFS_STORAGE_ERROR) {
        return INFINFS_DISK_PROBE_IO_ERROR;
    }

    return INFINFS_DISK_PROBE_CORRUPT;
}

int infinfs_disk_format_volume(const infinfs_disk_io_t *disk)
{
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE];
    infinfs_disk_superblock_t superblock;
    infinfs_disk_node_t node;
    uint8_t *format_buffer = disk != 0 && disk->batch_buffer != 0
        ? disk->batch_buffer
        : disk_scan_batch;

    if (disk == 0 || disk->read == 0 || disk->write == 0) {
        return 0;
    }

    /*
     * Refuse to format unless the entire physical disk is zero.
     * This protects data outside the filesystem metadata regions.
     */
    uint8_t *scan_buffer = disk->batch_buffer != 0
        ? disk->batch_buffer
        : disk_scan_batch;

    for (uint32_t first = 0U;
         first < INFINFS_DISK_TOTAL_SECTORS;) {
        uint32_t count = next_batch_size(
            INFINFS_DISK_TOTAL_SECTORS - first);

        if (!infinfs_disk_read_many(
                disk, first, count, scan_buffer) ||
            !sectors_are_zero(scan_buffer, count)) {
            return 0;
        }

        first += count;

        if (disk->progress != 0) {
            disk->progress(
                disk->context,
                INFINFS_DISK_PROGRESS_VERIFY,
                first,
                INFINFS_DISK_TOTAL_SECTORS);
        }
    }

    /*
     * Construct all 64 metadata records in the batch buffer.
     * Four 128-byte records fit in each 512-byte sector.
     */
    for (uint32_t s = 0U;
         s < INFINFS_DISK_METADATA_SECTORS;
         s++) {

        uint8_t *metadata_sector =
            &format_buffer[s * INFINFS_DISK_SECTOR_SIZE];

        for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
            metadata_sector[i] = 0U;
        }

        for (uint32_t slot = 0U; slot < 4U; slot++) {
            uint32_t index = s * 4U + slot;

            infinfs_disk_node_init(&node);

            if (index == 0U) {
                node.state = INFINFS_DISK_NODE_USED;
                node.type = INFINFS_DISK_NODE_DIRECTORY;
                node.parent = 0U;
                node.name[0] = '/';
            }

            if (!infinfs_disk_node_encode(
                    &node,
                    &metadata_sector[slot * INFINFS_DISK_NODE_SIZE])) {
                return 0;
            }
        }
    }

    if (!infinfs_disk_write_many(
            disk,
            INFINFS_DISK_METADATA_START,
            INFINFS_DISK_METADATA_SECTORS,
            format_buffer)) {
        return 0;
    }

    if (disk->progress != 0) {
        disk->progress(
            disk->context,
            INFINFS_DISK_PROGRESS_FORMAT_METADATA,
            INFINFS_DISK_METADATA_SECTORS,
            INFINFS_DISK_METADATA_SECTORS);
    }

    /*
     * Construct the allocation bitmap in the batch buffer.
     * Object-store sectors are permanently reserved.
     */
    for (uint32_t s = 0U;
         s < INFINFS_DISK_BITMAP_SECTORS;
         s++) {

        uint8_t *bitmap_sector =
            &format_buffer[s * INFINFS_DISK_SECTOR_SIZE];

        for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
            bitmap_sector[i] = 0U;
        }

        for (uint32_t i = 0U;
             i < INFINFS_DISK_SECTOR_SIZE * 8U;
             i++) {
            uint32_t bit = s * INFINFS_DISK_SECTOR_SIZE * 8U + i;
            uint32_t absolute_sector = INFINFS_DISK_DATA_START + bit;

            if (absolute_sector >= INFIN_DISK_OBJECT_STORE_START_SECTOR &&
                absolute_sector < INFIN_DISK_OBJECT_STORE_END_SECTOR) {
                bitmap_sector[i / 8U] |= (uint8_t)(1U << (i % 8U));
            }
        }
    }

    if (!infinfs_disk_write_many(
            disk,
            INFINFS_DISK_BITMAP_START,
            INFINFS_DISK_BITMAP_SECTORS,
            format_buffer)) {
        return 0;
    }

    if (disk->progress != 0) {
        disk->progress(
            disk->context,
            INFINFS_DISK_PROGRESS_FORMAT_BITMAP,
            INFINFS_DISK_BITMAP_SECTORS,
            INFINFS_DISK_BITMAP_SECTORS);
    }

    /*
     * Commit the format by writing the superblock last.
     */
    infinfs_disk_superblock_init(&superblock);

    if (!infinfs_disk_superblock_encode(&superblock, sector) ||
        !infinfs_disk_object_store_extension_encode(sector)) {
        return 0;
    }

    if (!infinfs_disk_write(
            disk, INFINFS_DISK_SUPERBLOCK_SECTOR, sector)) {
        return 0;
    }

    if (disk->progress != 0) {
        disk->progress(
            disk->context,
            INFINFS_DISK_PROGRESS_FORMAT_COMMIT,
            1U,
            1U);
    }

    return 1;
}


/*
 * Explicit destructive recovery operation.
 *
 * Unlike the automatic blank-disk formatter, this operation deliberately
 * erases every sector before creating a new filesystem. The caller must
 * obtain FORMAT write authorization before invoking it.
 */
int infinfs_disk_wipe_begin(
    infinfs_disk_wipe_context_t *wipe,
    const infinfs_disk_io_t *disk)
{
    if (wipe == 0 ||
        disk == 0 ||
        disk->write_many == 0 ||
        disk->batch_buffer == 0) {
        return 0;
    }

    wipe->disk = disk;
    wipe->next_sector = 0U;
    wipe->total_sectors = INFINFS_DISK_TOTAL_SECTORS;
    wipe->batch_sectors = INFINFS_DISK_WIPE_STEP_SECTORS;
    wipe->active = 1U;

    uint32_t batch_bytes =
        wipe->batch_sectors * INFINFS_DISK_SECTOR_SIZE;

    for (uint32_t i = 0U; i < batch_bytes; i++) {
        disk->batch_buffer[i] = 0U;
    }

    return 1;
}

infinfs_disk_wipe_result_t infinfs_disk_wipe_step(
    infinfs_disk_wipe_context_t *wipe,
    uint32_t max_batches)
{
    if (wipe == 0 ||
        !wipe->active ||
        wipe->disk == 0 ||
        max_batches == 0U) {
        return INFINFS_DISK_WIPE_ERROR;
    }

    for (uint32_t batch = 0U;
         batch < max_batches &&
         wipe->next_sector < wipe->total_sectors;
         batch++) {
        uint32_t remaining =
            wipe->total_sectors - wipe->next_sector;
        uint32_t count = remaining;

        if (count > wipe->batch_sectors) {
            count = wipe->batch_sectors;
        }

        if (!infinfs_disk_write_many(
                wipe->disk,
                wipe->next_sector,
                count,
                wipe->disk->batch_buffer)) {
            wipe->active = 0U;
            return INFINFS_DISK_WIPE_ERROR;
        }

        wipe->next_sector += count;
    }

    return wipe->next_sector >= wipe->total_sectors
        ? INFINFS_DISK_WIPE_COMPLETE
        : INFINFS_DISK_WIPE_MORE;
}

int infinfs_disk_wipe_finish(
    infinfs_disk_wipe_context_t *wipe)
{
    if (wipe == 0 ||
        !wipe->active ||
        wipe->disk == 0 ||
        wipe->next_sector < wipe->total_sectors) {
        return 0;
    }

    int result = infinfs_disk_format_volume(wipe->disk);
    wipe->active = 0U;
    return result;
}

int infinfs_disk_wipe_and_format_volume(
    const infinfs_disk_io_t *disk)
{
    infinfs_disk_wipe_context_t wipe;

    if (!infinfs_disk_wipe_begin(&wipe, disk)) {
        return 0;
    }

    infinfs_disk_wipe_result_t result;

    do {
        result = infinfs_disk_wipe_step(&wipe, 1U);
    } while (result == INFINFS_DISK_WIPE_MORE);

    if (result != INFINFS_DISK_WIPE_COMPLETE) {
        return 0;
    }

    return infinfs_disk_wipe_finish(&wipe);
}
