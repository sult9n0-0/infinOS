#include <stdio.h>
#include <string.h>

#include "disk_formatter.h"
#include "disk_mount.h"

#define TEST_DISK_SECTORS INFINFS_DISK_DATA_START

static uint8_t memory_disk[
    TEST_DISK_SECTORS * INFINFS_DISK_SECTOR_SIZE];

static int failed_write_sector = -1;
static uint32_t write_attempts;

static int backend_read(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (sector >= TEST_DISK_SECTORS) {
        return 0;
    }

    memcpy(buffer,
           &disk[sector * INFINFS_DISK_SECTOR_SIZE],
           INFINFS_DISK_SECTOR_SIZE);

    return 1;
}

static int backend_write(
    void *context,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    write_attempts++;

    if (sector >= TEST_DISK_SECTORS ||
        (int)sector == failed_write_sector) {
        return 0;
    }

    memcpy(&disk[sector * INFINFS_DISK_SECTOR_SIZE],
           buffer,
           INFINFS_DISK_SECTOR_SIZE);

    return 1;
}

static int check(int condition, const char *name)
{
    printf("%s: %s\n", condition ? "PASS" : "FAIL", name);
    return condition;
}

static int sector_is_zero(uint32_t sector)
{
    const uint8_t *data =
        &memory_disk[sector * INFINFS_DISK_SECTOR_SIZE];

    for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
        if (data[i] != 0U) {
            return 0;
        }
    }

    return 1;
}

static int validate_metadata(void)
{
    infinfs_disk_node_t node;

    for (uint32_t i = 0U; i < INFINFS_DISK_NODE_COUNT; i++) {
        uint32_t sector =
            INFINFS_DISK_METADATA_START + i / 4U;

        uint32_t offset =
            (i % 4U) * INFINFS_DISK_NODE_SIZE;

        const uint8_t *record =
            &memory_disk[
                sector * INFINFS_DISK_SECTOR_SIZE + offset];

        if (!infinfs_disk_node_decode(record, &node)) {
            return 0;
        }

        if (i == 0U) {
            if (node.state != INFINFS_DISK_NODE_USED ||
                node.type != INFINFS_DISK_NODE_DIRECTORY ||
                node.parent != 0U ||
                strcmp(node.name, "/") != 0) {
                return 0;
            }
        } else if (node.state != INFINFS_DISK_NODE_FREE) {
            return 0;
        }
    }

    return 1;
}

int main(void)
{
    int failures = 0;

    infinfs_disk_io_t disk = {
        .context = memory_disk,
        .read = backend_read,
        .write = backend_write
    };

    memset(memory_disk, 0, sizeof(memory_disk));
    failed_write_sector = -1;
    write_attempts = 0U;

    failures += !check(
        infinfs_disk_format_volume(&disk),
        "format zeroed disk");

    failures += !check(
        validate_metadata(),
        "validate root and all free metadata records");

    failures += !check(
        infinfs_disk_superblock_decode(memory_disk, &(infinfs_disk_superblock_t){0}),
        "validate committed superblock");

    int bitmap_zero = 1;
    for (uint32_t i = INFINFS_DISK_BITMAP_START;
         i < INFINFS_DISK_DATA_START;
         i++) {
        if (!sector_is_zero(i)) {
            bitmap_zero = 0;
            break;
        }
    }

    failures += !check(bitmap_zero, "bitmap initialized to zero");

    failures += !check(
        infinfs_disk_mount(&disk) == INFINFS_OK,
        "mount freshly formatted filesystem");

    /*
     * A second format must refuse to overwrite the filesystem.
     */
    uint32_t previous_attempts = write_attempts;

    failures += !check(
        !infinfs_disk_format_volume(&disk),
        "refuse to format nonzero reserved region");

    failures += !check(
        write_attempts == previous_attempts,
        "refusal performs no writes");

    /*
     * Simulate an interrupted format. The superblock must
     * remain zero when a metadata write fails.
     */
    memset(memory_disk, 0, sizeof(memory_disk));
    failed_write_sector = 2;
    write_attempts = 0U;

    failures += !check(
        !infinfs_disk_format_volume(&disk),
        "report metadata write failure");

    failures += !check(
        sector_is_zero(INFINFS_DISK_SUPERBLOCK_SECTOR),
        "failed format leaves superblock uncommitted");

    failed_write_sector = -1;

    printf("%s: disk formatter tests\n",
           failures == 0 ? "PASS" : "FAIL");

    return failures == 0 ? 0 : 1;
}
