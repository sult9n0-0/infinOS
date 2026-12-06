#include <stdio.h>
#include <string.h>

#include "disk_formatter.h"
#include "disk_mount.h"

#define TEST_DISK_SECTORS INFINFS_DISK_TOTAL_SECTORS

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

    int bitmap_valid = 1;

    for (uint32_t sector = INFINFS_DISK_DATA_START;
         sector < INFINFS_DISK_DATA_START +
                  INFINFS_DISK_DATA_SECTORS;
         sector++) {

        uint32_t bit = sector - INFINFS_DISK_DATA_START;
        uint32_t byte_offset = bit / 8U;
        uint32_t bitmap_sector =
            INFINFS_DISK_BITMAP_START +
            byte_offset / INFINFS_DISK_SECTOR_SIZE;
        uint32_t bitmap_offset =
            byte_offset % INFINFS_DISK_SECTOR_SIZE;

        uint8_t value = memory_disk[
            bitmap_sector * INFINFS_DISK_SECTOR_SIZE +
            bitmap_offset];

        int allocated =
            (value & (uint8_t)(1U << (bit % 8U))) != 0U;

        int expected =
            sector >= INFIN_DISK_OBJECT_STORE_START_SECTOR &&
            sector < INFIN_DISK_OBJECT_STORE_END_SECTOR;

        if (allocated != expected) {
            bitmap_valid = 0;
            break;
        }
    }

    failures += !check(
        bitmap_valid,
        "bitmap reserves object-store sectors only");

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

    memset(memory_disk, 0, sizeof(memory_disk));
    memory_disk[
        INFIN_DISK_OBJECT_STORE_START_SECTOR *
        INFINFS_DISK_SECTOR_SIZE] = 0xA5U;
    write_attempts = 0U;

    failures += !check(
        !infinfs_disk_format_volume(&disk),
        "refuse format when object-store region is nonzero");

    failures += !check(
        write_attempts == 0U,
        "reserved-region refusal performs no writes");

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
