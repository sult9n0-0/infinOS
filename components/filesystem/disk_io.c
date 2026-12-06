#include "disk_io.h"

int infinfs_disk_read(
    const infinfs_disk_io_t *disk,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    if (disk == 0 || disk->read == 0 || buffer == 0 ||
        sector >= INFINFS_DISK_TOTAL_SECTORS) {
        return 0;
    }

    return disk->read(disk->context, sector, buffer);
}

int infinfs_disk_write(
    const infinfs_disk_io_t *disk,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    if (disk == 0 || disk->write == 0 || buffer == 0 ||
        sector >= INFINFS_DISK_TOTAL_SECTORS) {
        return 0;
    }

    return disk->write(disk->context, sector, buffer);
}
