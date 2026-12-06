#include <stdio.h>
#include <string.h>

#include "disk_io.h"

static uint8_t memory_disk[INFINFS_DISK_SECTOR_SIZE * 2U];

static int backend_read(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (sector >= 2U) {
        return 0;
    }

    memcpy(buffer, disk + sector * INFINFS_DISK_SECTOR_SIZE,
           INFINFS_DISK_SECTOR_SIZE);
    return 1;
}

static int backend_write(
    void *context,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (sector >= 2U) {
        return 0;
    }

    memcpy(disk + sector * INFINFS_DISK_SECTOR_SIZE,
           buffer, INFINFS_DISK_SECTOR_SIZE);
    return 1;
}

static int backend_error(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    (void)context;
    (void)sector;
    (void)buffer;
    return 0;
}

static int check(int condition, const char *name)
{
    printf("%s: %s\n", condition ? "PASS" : "FAIL", name);
    return condition;
}

int main(void)
{
    uint8_t input[INFINFS_DISK_SECTOR_SIZE];
    uint8_t output[INFINFS_DISK_SECTOR_SIZE];

    infinfs_disk_io_t disk = {
        .context = memory_disk,
        .read = backend_read,
        .write = backend_write
    };

    int failures = 0;

    memset(input, 0xA5, sizeof(input));
    memset(output, 0, sizeof(output));

    failures += !check(
        infinfs_disk_write(&disk, 0U, input),
        "write sector");

    failures += !check(
        infinfs_disk_read(&disk, 0U, output),
        "read sector");

    failures += !check(
        memcmp(input, output, sizeof(input)) == 0,
        "read data matches written data");

    failures += !check(
        !infinfs_disk_read(&disk, INFINFS_DISK_TOTAL_SECTORS,
                           output),
        "reject out-of-range read");

    failures += !check(
        !infinfs_disk_write(&disk, INFINFS_DISK_TOTAL_SECTORS,
                            input),
        "reject out-of-range write");

    failures += !check(
        !infinfs_disk_read(0, 0U, output),
        "reject null disk");

    failures += !check(
        !infinfs_disk_read(&disk, 0U, 0),
        "reject null read buffer");

    infinfs_disk_io_t no_read = {
        .context = memory_disk,
        .read = 0,
        .write = backend_write
    };

    failures += !check(
        !infinfs_disk_read(&no_read, 0U, output),
        "reject missing read callback");

    infinfs_disk_io_t no_write = {
        .context = memory_disk,
        .read = backend_read,
        .write = 0
    };

    failures += !check(
        !infinfs_disk_write(&no_write, 0U, input),
        "reject missing write callback");

    infinfs_disk_io_t failed_backend = {
        .context = 0,
        .read = backend_error,
        .write = 0
    };

    failures += !check(
        !infinfs_disk_read(&failed_backend, 0U, output),
        "propagate backend read failure");

    printf("\nDisk I/O tests: %d failure(s)\n", failures);
    return failures != 0;
}
