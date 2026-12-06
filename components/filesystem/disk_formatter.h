#ifndef INFINFS_DISK_FORMATTER_H
#define INFINFS_DISK_FORMATTER_H

#include "disk_io.h"

/*
 * Format an entirely zeroed InfinFS disk.
 *
 * Returns 1 on success, 0 on validation or I/O failure.
 * The superblock is written last.
 */
int infinfs_disk_format_volume(const infinfs_disk_io_t *disk);

#endif
