#ifndef INFINFS_DISK_FORMATTER_H
#define INFINFS_DISK_FORMATTER_H

#include "disk_io.h"

#define INFINFS_DISK_WIPE_STEP_SECTORS 16384U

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

typedef struct {
    const infinfs_disk_io_t *disk;
    uint32_t next_sector;
    uint32_t total_sectors;
    uint32_t batch_sectors;
    uint8_t active;
} infinfs_disk_wipe_context_t;

typedef enum {
    INFINFS_DISK_WIPE_ERROR = -1,
    INFINFS_DISK_WIPE_MORE = 0,
    INFINFS_DISK_WIPE_COMPLETE = 1
} infinfs_disk_wipe_result_t;

/*
 * Begin a resumable destructive disk wipe.
 * The caller must obtain FORMAT write authorization first.
 */
int infinfs_disk_wipe_begin(
    infinfs_disk_wipe_context_t *wipe,
    const infinfs_disk_io_t *disk);

/*
 * Erase at most max_batches batches.
 * Returns MORE, COMPLETE, or ERROR.
 */
infinfs_disk_wipe_result_t infinfs_disk_wipe_step(
    infinfs_disk_wipe_context_t *wipe,
    uint32_t max_batches);

/*
 * Format the disk after a completed wipe.
 */
int infinfs_disk_wipe_finish(
    infinfs_disk_wipe_context_t *wipe);

int infinfs_disk_wipe_and_format_volume(
    const infinfs_disk_io_t *disk);

#endif
