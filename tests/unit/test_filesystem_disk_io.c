#include <stdio.h>
#include <string.h>

#include "disk_io.h"

static uint8_t memory_disk[INFINFS_DISK_SECTOR_SIZE * 2U];
static uint32_t write_many_calls;
static uint32_t single_write_calls;
static int fail_batch_write;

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

    single_write_calls++;

    if (sector >= 2U) {
        return 0;
    }

    memcpy(disk + sector * INFINFS_DISK_SECTOR_SIZE,
           buffer, INFINFS_DISK_SECTOR_SIZE);
    return 1;
}

static int backend_write_many(
    void *context,
    uint32_t first_sector,
    uint32_t sector_count,
    const uint8_t *buffer)
{
    uint8_t *disk = context;

    write_many_calls++;

    if (fail_batch_write ||
        buffer == NULL ||
        sector_count == 0U ||
        first_sector >= 2U ||
        sector_count > 2U - first_sector) {
        return 0;
    }

    memcpy(
        disk + first_sector * INFINFS_DISK_SECTOR_SIZE,
        buffer,
        sector_count * INFINFS_DISK_SECTOR_SIZE);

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

static int backend_read_many(
    void *context,
    uint32_t first_sector,
    uint32_t sector_count,
    uint8_t *buffer)
{
    uint8_t *disk = context;

    if (sector_count == 0U ||
        first_sector >= 2U ||
        sector_count > 2U - first_sector) {
        return 0;
    }

    memcpy(buffer,
           disk + first_sector * INFINFS_DISK_SECTOR_SIZE,
           sector_count * INFINFS_DISK_SECTOR_SIZE);
    return 1;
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

    uint8_t batch_output[2U * INFINFS_DISK_SECTOR_SIZE];
    infinfs_disk_io_t batch_disk = {
        .context = memory_disk,
        .read = backend_read,
        .write = backend_write,
        .read_many = backend_read_many,
        .write_many = backend_write_many
    };

    memset(batch_output, 0, sizeof(batch_output));

    failures += !check(
        infinfs_disk_read_many(&batch_disk, 0U, 2U, batch_output),
        "read multiple sectors through batch callback");

    failures += !check(
        memcmp(batch_output, memory_disk, sizeof(batch_output)) == 0,
        "batch callback returns consecutive sector contents");

    uint8_t batch_input[2U * INFINFS_DISK_SECTOR_SIZE];

    memset(batch_input, 0x3C, INFINFS_DISK_SECTOR_SIZE);
    memset(
        batch_input + INFINFS_DISK_SECTOR_SIZE,
        0xC3,
        INFINFS_DISK_SECTOR_SIZE);

    write_many_calls = 0U;
    failures += !check(
        infinfs_disk_write_many(&batch_disk, 0U, 2U, batch_input),
        "write multiple sectors through batch callback");

    failures += !check(
        write_many_calls == 1U,
        "batch write callback invoked exactly once");

    failures += !check(
        memcmp(memory_disk, batch_input, sizeof(batch_input)) == 0,
        "batch write stores consecutive sector contents");

    fail_batch_write = 1;
    failures += !check(
        !infinfs_disk_write_many(&batch_disk, 0U, 2U, batch_input),
        "propagate batch write failure");
    fail_batch_write = 0;

    infinfs_disk_io_t fallback_disk = {
        .context = memory_disk,
        .read = backend_read,
        .write = backend_write
    };

    single_write_calls = 0U;
    failures += !check(
        infinfs_disk_write_many(
            &fallback_disk, 0U, 2U, batch_input),
        "fallback writes multiple sectors individually");

    failures += !check(
        single_write_calls == 2U,
        "single-sector fallback invokes write twice");

    failures += !check(
        memcmp(memory_disk, batch_input, sizeof(batch_input)) == 0,
        "single-sector fallback preserves batch data");

    failures += !check(
        !infinfs_disk_read_many(
            &batch_disk, 1U, 2U, batch_output),
        "reject batch extending beyond disk");

    failures += !check(
        !infinfs_disk_read_many(
            &batch_disk, 0U, 0U, batch_output),
        "reject empty batch read");

    failures += !check(
        !infinfs_disk_read_many(
            &batch_disk, 0U,
            INFINFS_DISK_MAX_READ_SECTORS + 1U,
            batch_output),
        "reject batch larger than configured maximum");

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
