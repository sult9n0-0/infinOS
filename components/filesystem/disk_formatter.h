#ifndef INFINFS_DISK_FORMATTER_H
#define INFINFS_DISK_FORMATTER_H

#include "disk_io.h"

typedef enum {
    INFINFS_DISK_PROBE_IO_ERROR = -1,
    INFINFS_DISK_PROBE_CORRUPT = 0,
    INFINFS_DISK_PROBE_BLANK_CANDIDATE = 1,
    INFINFS_DISK_PROBE_FORMATTED = 2
} infinfs_disk_probe_result_t;

/*
 * Inspect the superblock. A blank candidate must pass the
 * formatter's full-disk zero scan before any writes occur.
 */
infinfs_disk_probe_result_t infinfs_disk_probe(
    const infinfs_disk_io_t *disk);

/*
 * Format an entirely zeroed InfinFS disk.
 *
 * Returns 1 on success, 0 on validation or I/O failure.
 * The superblock is written last.
 */
int infinfs_disk_format_volume(const infinfs_disk_io_t *disk);

int infinfs_disk_wipe_and_format_volume(
    const infinfs_disk_io_t *disk);

#endif
