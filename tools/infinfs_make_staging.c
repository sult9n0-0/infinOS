#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "disk_formatter.h"

#define STAGING_SECTORS INFINFS_DISK_DATA_START
#define STAGING_SIZE \
    (STAGING_SECTORS * INFINFS_DISK_SECTOR_SIZE)

static uint8_t memory_disk[STAGING_SIZE];

static int memory_read(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (disk == NULL || buffer == NULL ||
        sector >= STAGING_SECTORS) {
        return 0;
    }

    memcpy(buffer,
           &disk[sector * INFINFS_DISK_SECTOR_SIZE],
           INFINFS_DISK_SECTOR_SIZE);
    return 1;
}

static int memory_write(
    void *context,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (disk == NULL || buffer == NULL ||
        sector >= STAGING_SECTORS) {
        return 0;
    }

    memcpy(&disk[sector * INFINFS_DISK_SECTOR_SIZE],
           buffer,
           INFINFS_DISK_SECTOR_SIZE);
    return 1;
}

int main(int argc, char **argv)
{
    infinfs_disk_io_t disk = {
        .context = memory_disk,
        .read = memory_read,
        .write = memory_write
    };
    int fd;
    size_t written = 0U;

    if (argc != 2) {
        fprintf(stderr, "Usage: %s OUTPUT.raw\n", argv[0]);
        return 1;
    }

    if (!infinfs_disk_format_volume(&disk)) {
        fprintf(stderr, "InfinFS staging format failed\n");
        return 1;
    }

    fd = open(argv[1], O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        fprintf(stderr, "Cannot create %s: %s\n",
                argv[1], strerror(errno));
        return 1;
    }

    while (written < sizeof(memory_disk)) {
        ssize_t result = write(
            fd,
            &memory_disk[written],
            sizeof(memory_disk) - written);

        if (result < 0 && errno == EINTR) {
            continue;
        }

        if (result <= 0) {
            fprintf(stderr, "Staging write failed: %s\n",
                    strerror(errno));
            close(fd);
            unlink(argv[1]);
            return 1;
        }

        written += (size_t)result;
    }

    if (fsync(fd) != 0 || close(fd) != 0) {
        fprintf(stderr, "Staging file finalization failed\n");
        unlink(argv[1]);
        return 1;
    }

    printf("Created %s: %u bytes (%u sectors)\n",
           argv[1],
           (unsigned int)sizeof(memory_disk),
           (unsigned int)STAGING_SECTORS);

    return 0;
}
