#include <stdio.h>
#include <stdlib.h>

#include "disk_bitmap.h"

static int check(int condition, const char *name)
{
    printf("%s: %s\n", condition ? "PASS" : "FAIL", name);
    return condition ? 0 : 1;
}

int main(void)
{
    uint8_t *bitmap = malloc(INFINFS_BITMAP_SIZE);
    int failures = 0;
    uint32_t first = 0U;

    if (bitmap == NULL) {
        return 1;
    }

    infinfs_bitmap_init(bitmap);

    failures += check(
        !infinfs_bitmap_is_allocated(bitmap, INFINFS_DISK_DATA_START),
        "new bitmap sectors are free");

    failures += check(
        infinfs_bitmap_allocate(bitmap, 4U, &first) &&
        first == INFINFS_DISK_DATA_START,
        "allocate first contiguous extent");

    failures += check(
        infinfs_bitmap_is_allocated(bitmap, first + 3U),
        "allocated sectors are marked");

    failures += check(
        infinfs_bitmap_release(bitmap, first, 4U),
        "release allocated extent");

    failures += check(
        !infinfs_bitmap_is_allocated(bitmap, first),
        "released sectors are free");

    failures += check(
        infinfs_bitmap_is_allocated(
            bitmap, INFIN_DISK_OBJECT_STORE_START_SECTOR),
        "object-store start sector is reserved");

    failures += check(
        infinfs_bitmap_is_allocated(
            bitmap, INFIN_DISK_OBJECT_STORE_END_SECTOR - 1U),
        "object-store final sector is reserved");

    failures += check(
        !infinfs_bitmap_release(
            bitmap,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            1U),
        "cannot release reserved object-store sector");

    failures += check(
        !infinfs_bitmap_release(
            bitmap,
            INFIN_DISK_OBJECT_STORE_START_SECTOR - 1U,
            2U),
        "cannot release extent crossing reservation");

    uint32_t before_reservation =
        INFIN_DISK_OBJECT_STORE_START_SECTOR -
        INFINFS_DISK_DATA_START;

    for (uint32_t bit = 0U; bit < before_reservation; bit++) {
        bitmap[bit / 8U] |= (uint8_t)(1U << (bit % 8U));
    }

    uint32_t after_reservation = 0U;

    failures += check(
        infinfs_bitmap_allocate(bitmap, 1U, &after_reservation) &&
        after_reservation == INFIN_DISK_OBJECT_STORE_END_SECTOR,
        "allocator skips reserved region");

    infinfs_bitmap_init(bitmap);

    uint32_t a = 0U;
    uint32_t b = 0U;

    failures += check(
        infinfs_bitmap_allocate(bitmap, 2U, &a) &&
        infinfs_bitmap_allocate(bitmap, 2U, &b) &&
        b == a + 2U,
        "allocate consecutive extents");

    failures += check(
        !infinfs_bitmap_release(bitmap, a, 5U),
        "reject partially unallocated release");

    failures += check(
        infinfs_bitmap_is_allocated(bitmap, a) &&
        infinfs_bitmap_is_allocated(bitmap, a + 1U) &&
        infinfs_bitmap_is_allocated(bitmap, a + 2U) &&
        infinfs_bitmap_is_allocated(bitmap, a + 3U),
        "failed release leaves allocation unchanged");

    failures += check(
        !infinfs_bitmap_allocate(
            bitmap, INFINFS_DISK_DATA_SECTORS + 1U, &first),
        "reject oversized allocation");

    failures += check(
        !infinfs_bitmap_release(
            bitmap, INFINFS_DISK_DATA_START - 1U, 1U),
        "reject sector outside data region");

    failures += check(
        !infinfs_bitmap_allocate(bitmap, 1U, NULL),
        "reject null allocation output");

    free(bitmap);

    printf("Disk bitmap tests: %s\n",
           failures == 0 ? "PASS" : "FAIL");

    return failures == 0 ? 0 : 1;
}
