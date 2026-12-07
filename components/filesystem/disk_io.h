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

#define INFINFS_DISK_MAX_READ_SECTORS 16384U

typedef enum {
    INFINFS_DISK_PROGRESS_VERIFY = 1,
    INFINFS_DISK_PROGRESS_FORMAT_METADATA,
    INFINFS_DISK_PROGRESS_FORMAT_BITMAP,
    INFINFS_DISK_PROGRESS_FORMAT_COMMIT,
    INFINFS_DISK_PROGRESS_MOUNT
} infinfs_disk_progress_phase_t;

typedef void (*infinfs_disk_progress_fn)(
    void *context,
    infinfs_disk_progress_phase_t phase,
    uint32_t completed,
    uint32_t total);

typedef int (*infinfs_disk_read_many_fn)(
    void *context,
    uint32_t first_sector,
    uint32_t sector_count,
    uint8_t *buffer);

typedef int (*infinfs_disk_write_many_fn)(
    void *context,
    uint32_t first_sector,
    uint32_t sector_count,
    const uint8_t *buffer);

typedef struct {
    void *context;
    infinfs_disk_read_fn read;
    infinfs_disk_write_fn write;
    infinfs_disk_read_many_fn read_many;

    /* Optional caller-owned buffer for large batch reads. */
    uint8_t *batch_buffer;

    infinfs_disk_progress_fn progress;

    /* Optional callback for contiguous multi-sector writes. */
    infinfs_disk_write_many_fn write_many;
} infinfs_disk_io_t;

int infinfs_disk_read(
    const infinfs_disk_io_t *disk,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE]);

int infinfs_disk_write(
    const infinfs_disk_io_t *disk,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE]);

int infinfs_disk_read_many(
    const infinfs_disk_io_t *disk,
    uint32_t first_sector,
    uint32_t sector_count,
    uint8_t *buffer);

int infinfs_disk_write_many(
    const infinfs_disk_io_t *disk,
    uint32_t first_sector,
    uint32_t sector_count,
    const uint8_t *buffer);

#endif
