#ifndef INFINFS_DISK_IO_H
#define INFINFS_DISK_IO_H

#include <stdint.h>

#include "disk_format.h"

typedef int (*infinfs_disk_read_fn)(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE]);

typedef int (*infinfs_disk_write_fn)(
    void *context,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE]);

typedef struct {
    void *context;
    infinfs_disk_read_fn read;
    infinfs_disk_write_fn write;
} infinfs_disk_io_t;

int infinfs_disk_read(
    const infinfs_disk_io_t *disk,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE]);

int infinfs_disk_write(
    const infinfs_disk_io_t *disk,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE]);

#endif
