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

int infinfs_disk_read_many(
    const infinfs_disk_io_t *disk,
    uint32_t first_sector,
    uint32_t sector_count,
    uint8_t *buffer)
{
    if (disk == 0 || disk->read == 0 || buffer == 0 ||
        sector_count == 0U ||
        sector_count > INFINFS_DISK_MAX_READ_SECTORS ||
        first_sector >= INFINFS_DISK_TOTAL_SECTORS ||
        sector_count > INFINFS_DISK_TOTAL_SECTORS - first_sector) {
        return 0;
    }

    if (disk->read_many != 0) {
        return disk->read_many(
            disk->context, first_sector, sector_count, buffer);
    }

    for (uint32_t i = 0U; i < sector_count; i++) {
        if (!infinfs_disk_read(
                disk,
                first_sector + i,
                &buffer[i * INFINFS_DISK_SECTOR_SIZE])) {
            return 0;
        }
    }

    return 1;
}


int infinfs_disk_write_many(
    const infinfs_disk_io_t *disk,
    uint32_t first_sector,
    uint32_t sector_count,
    const uint8_t *buffer)
{
    if (disk == 0 || disk->write == 0 || buffer == 0 ||
        sector_count == 0U ||
        sector_count > INFINFS_DISK_MAX_READ_SECTORS ||
        first_sector >= INFINFS_DISK_TOTAL_SECTORS ||
        sector_count > INFINFS_DISK_TOTAL_SECTORS - first_sector) {
        return 0;
    }

    if (disk->write_many != 0) {
        return disk->write_many(
            disk->context, first_sector, sector_count, buffer);
    }

    for (uint32_t i = 0U; i < sector_count; i++) {
        if (!infinfs_disk_write(
                disk,
                first_sector + i,
                &buffer[i * INFINFS_DISK_SECTOR_SIZE])) {
            return 0;
        }
    }

    return 1;
}
