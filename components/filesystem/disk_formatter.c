#include "disk_formatter.h"

#include "disk_format.h"
#include "disk_mount.h"

static uint8_t disk_scan_batch[
    INFINFS_DISK_MAX_READ_SECTORS * INFINFS_DISK_SECTOR_SIZE];

static int sectors_are_zero(
    const uint8_t *buffer,
    uint32_t sector_count)
{
    uint32_t byte_count =
        sector_count * INFINFS_DISK_SECTOR_SIZE;

    for (uint32_t i = 0U; i < byte_count; i++) {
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
        !infinfs_disk_object_store_extension_validate(sector)) {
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

    if (disk == 0 || disk->read == 0 || disk->write == 0) {
        return 0;
    }

    /*
     * Refuse to format unless the entire physical disk is zero.
     * This protects data outside the filesystem metadata regions.
     */
    for (uint32_t first = 0U;
         first < INFINFS_DISK_TOTAL_SECTORS;) {
        uint32_t count = next_batch_size(
            INFINFS_DISK_TOTAL_SECTORS - first);

        if (!infinfs_disk_read_many(
                disk, first, count, disk_scan_batch) ||
            !sectors_are_zero(disk_scan_batch, count)) {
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
     * Construct and write all 64 metadata records.
     * Four 128-byte records fit in each 512-byte sector.
     */
    for (uint32_t s = 0U;
         s < INFINFS_DISK_METADATA_SECTORS;
         s++) {

        for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
            sector[i] = 0U;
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
                    &sector[slot * INFINFS_DISK_NODE_SIZE])) {
                return 0;
            }
        }

        if (!infinfs_disk_write(
                disk, INFINFS_DISK_METADATA_START + s, sector)) {
            return 0;
        }

        if (disk->progress != 0) {
            disk->progress(
                disk->context,
                INFINFS_DISK_PROGRESS_FORMAT_METADATA,
                s + 1U,
                INFINFS_DISK_METADATA_SECTORS);
        }
    }

    /*
     * Initialize the allocation bitmap.
     * Object-store sectors are permanently reserved.
     */
    for (uint32_t s = 0U;
         s < INFINFS_DISK_BITMAP_SECTORS;
         s++) {

        for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
            sector[i] = 0U;
        }

        for (uint32_t i = 0U;
             i < INFINFS_DISK_SECTOR_SIZE * 8U;
             i++) {
            uint32_t bit = s * INFINFS_DISK_SECTOR_SIZE * 8U + i;
            uint32_t absolute_sector = INFINFS_DISK_DATA_START + bit;

            if (absolute_sector >= INFIN_DISK_OBJECT_STORE_START_SECTOR &&
                absolute_sector < INFIN_DISK_OBJECT_STORE_END_SECTOR) {
                sector[i / 8U] |= (uint8_t)(1U << (i % 8U));
            }
        }

        if (!infinfs_disk_write(
                disk, INFINFS_DISK_BITMAP_START + s, sector)) {
            return 0;
        }

        if (disk->progress != 0) {
            disk->progress(
                disk->context,
                INFINFS_DISK_PROGRESS_FORMAT_BITMAP,
                s + 1U,
                INFINFS_DISK_BITMAP_SECTORS);
        }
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
