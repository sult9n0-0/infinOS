#include "disk_bitmap.h"

static uint32_t sector_to_bit(uint32_t sector)
{
    return sector - INFINFS_DISK_DATA_START;
}

static int reserved_sector(uint32_t sector)
{
    return sector >= INFIN_DISK_OBJECT_STORE_START_SECTOR &&
           sector < INFIN_DISK_OBJECT_STORE_END_SECTOR;
}

static int valid_range(uint32_t first_sector, uint32_t count)
{
    if (count == 0U ||
        first_sector < INFINFS_DISK_DATA_START ||
        first_sector >= INFINFS_DISK_DATA_START +
                        INFINFS_DISK_DATA_SECTORS) {
        return 0;
    }

    return count <= INFINFS_DISK_DATA_START +
                    INFINFS_DISK_DATA_SECTORS -
                    first_sector;
}

static void set_bit(uint8_t *bitmap, uint32_t bit)
{
    bitmap[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
}

static void clear_bit(uint8_t *bitmap, uint32_t bit)
{
    bitmap[bit / 8U] &= (uint8_t)~(1U << (bit % 8U));
}

static int bit_is_set(const uint8_t *bitmap, uint32_t bit)
{
    return (bitmap[bit / 8U] &
            (uint8_t)(1U << (bit % 8U))) != 0U;
}

void infinfs_bitmap_init(uint8_t *bitmap)
{
    if (bitmap == 0) {
        return;
    }

    for (uint32_t i = 0U; i < INFINFS_BITMAP_SIZE; i++) {
        bitmap[i] = 0U;
    }

    for (uint32_t sector = INFIN_DISK_OBJECT_STORE_START_SECTOR;
         sector < INFIN_DISK_OBJECT_STORE_END_SECTOR;
         sector++) {
        set_bit(bitmap, sector_to_bit(sector));
    }
}

int infinfs_bitmap_is_allocated(
    const uint8_t *bitmap,
    uint32_t sector)
{
    if (bitmap == 0 || !valid_range(sector, 1U)) {
        return 0;
    }

    if (reserved_sector(sector)) {
        return 1;
    }

    return bit_is_set(bitmap, sector_to_bit(sector));
}

int infinfs_bitmap_allocate(
    uint8_t *bitmap,
    uint32_t sector_count,
    uint32_t *first_sector)
{
    if (bitmap == 0 || first_sector == 0 ||
        sector_count == 0U ||
        sector_count > INFINFS_DISK_DATA_SECTORS) {
        return 0;
    }

    uint32_t run = 0U;
    uint32_t run_start = 0U;

    for (uint32_t bit = 0U;
         bit < INFINFS_DISK_DATA_SECTORS;
         bit++) {

        uint32_t sector = INFINFS_DISK_DATA_START + bit;

        if (reserved_sector(sector)) {
            run = 0U;
            continue;
        }

        if (!bit_is_set(bitmap, bit)) {
            if (run == 0U) {
                run_start = bit;
            }

            run++;

            if (run == sector_count) {
                for (uint32_t i = 0U; i < sector_count; i++) {
                    set_bit(bitmap, run_start + i);
                }

                *first_sector = INFINFS_DISK_DATA_START + run_start;
                return 1;
            }
        } else {
            run = 0U;
        }
    }

    return 0;
}

int infinfs_bitmap_release(
    uint8_t *bitmap,
    uint32_t first_sector,
    uint32_t sector_count)
{
    if (bitmap == 0 ||
        !valid_range(first_sector, sector_count)) {
        return 0;
    }

    uint32_t end_sector = first_sector + sector_count;

    if (first_sector < INFIN_DISK_OBJECT_STORE_END_SECTOR &&
        end_sector > INFIN_DISK_OBJECT_STORE_START_SECTOR) {
        return 0;
    }

    uint32_t first_bit = sector_to_bit(first_sector);

    for (uint32_t i = 0U; i < sector_count; i++) {
        if (!bit_is_set(bitmap, first_bit + i)) {
            return 0;
        }
    }

    for (uint32_t i = 0U; i < sector_count; i++) {
        clear_bit(bitmap, first_bit + i);
    }

    return 1;
}
