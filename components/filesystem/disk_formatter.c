#include "disk_formatter.h"

#include "disk_format.h"

static int sector_is_zero(
    const uint8_t sector[INFINFS_DISK_SECTOR_SIZE])
{
    for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
        if (sector[i] != 0U) {
            return 0;
        }
    }

    return 1;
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
     * Refuse to overwrite any existing contents in the
     * reserved filesystem region.
     */
    for (uint32_t i = 0U; i < INFINFS_DISK_DATA_START; i++) {
        if (!infinfs_disk_read(disk, i, sector) ||
            !sector_is_zero(sector)) {
            return 0;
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
    }

    /* Initialize the allocation bitmap as entirely free. */
    for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
        sector[i] = 0U;
    }

    for (uint32_t s = 0U;
         s < INFINFS_DISK_BITMAP_SECTORS;
         s++) {

        if (!infinfs_disk_write(
                disk, INFINFS_DISK_BITMAP_START + s, sector)) {
            return 0;
        }
    }

    /*
     * Commit the format by writing the superblock last.
     */
    infinfs_disk_superblock_init(&superblock);

    if (!infinfs_disk_superblock_encode(&superblock, sector)) {
        return 0;
    }

    return infinfs_disk_write(
        disk, INFINFS_DISK_SUPERBLOCK_SECTOR, sector);
}
