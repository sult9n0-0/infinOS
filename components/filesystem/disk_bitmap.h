#ifndef INFINFS_DISK_BITMAP_H
#define INFINFS_DISK_BITMAP_H

#include <stdint.h>

#include "disk_format.h"

#define INFINFS_BITMAP_SIZE \
    (INFINFS_DISK_BITMAP_SECTORS * INFINFS_DISK_SECTOR_SIZE)

void infinfs_bitmap_init(uint8_t *bitmap);

int infinfs_bitmap_allocate(
    uint8_t *bitmap,
    uint32_t sector_count,
    uint32_t *first_sector);

int infinfs_bitmap_release(
    uint8_t *bitmap,
    uint32_t first_sector,
    uint32_t sector_count);

int infinfs_bitmap_is_allocated(
    const uint8_t *bitmap,
    uint32_t sector);

#endif
