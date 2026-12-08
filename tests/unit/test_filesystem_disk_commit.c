#include <stdio.h>
#include <string.h>

#include "disk_commit.h"
#include "disk_mount.h"

#define TEST_SECTORS \
    (1U + INFINFS_DISK_METADATA_SECTORS)

static uint8_t memory_disk[
    TEST_SECTORS * INFINFS_DISK_SECTOR_SIZE];

static int failed_sector = -1;

static int disk_read(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (sector >= TEST_SECTORS) {
        return 0;
    }

    memcpy(buffer,
           &disk[sector * INFINFS_DISK_SECTOR_SIZE],
           INFINFS_DISK_SECTOR_SIZE);
    return 1;
}

static int disk_write(
    void *context,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (sector >= TEST_SECTORS ||
        (int)sector == failed_sector) {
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

int main(void)
{
    int failures = 0;
    infinfs_restore_node_t snapshot[INFINFS_MAX_NODES];

    infinfs_disk_io_t disk = {
        .context = memory_disk,
        .read = disk_read,
        .write = disk_write
    };

    memset(memory_disk, 0, sizeof(memory_disk));

    infinfs_init();

    failures += !check(
        infinfs_mkdir("/home") == INFINFS_OK &&
        infinfs_create("/home/note") == INFINFS_OK,
        "prepare namespace");

    failures += !check(
        infinfs_snapshot(snapshot) == INFINFS_OK,
        "capture namespace");

    failures += !check(
        infinfs_disk_commit(&disk, snapshot) == INFINFS_OK,
        "commit namespace metadata");

    infinfs_init();

    failures += !check(
        infinfs_disk_mount(&disk) == INFINFS_OK,
        "remount committed metadata");

    infinfs_entry_t entries[4];
    size_t count = 0U;

    failures += !check(
        infinfs_list("/home", entries, 4U, &count) == INFINFS_OK &&
        count == 1U &&
        strcmp(entries[0].name, "note") == 0 &&
        entries[0].type == INFINFS_FILE,
        "recover committed directory and file");

    uint8_t v2_sector[INFINFS_DISK_SECTOR_SIZE];
    uint8_t expected_extension[24];

    failures += !check(
        disk_read(&disk, INFINFS_DISK_SUPERBLOCK_SECTOR, v2_sector) &&
        infinfs_disk_object_store_extension_v2_encode(v2_sector) &&
        disk_write(&disk, INFINFS_DISK_SUPERBLOCK_SECTOR, v2_sector),
        "prepare V2 extension");

    memcpy(expected_extension, v2_sector + 48U,
           sizeof(expected_extension));

    failures += !check(
        infinfs_disk_commit(&disk, snapshot) == INFINFS_OK,
        "commit filesystem metadata with V2 extension");

    failures += !check(
        disk_read(&disk, INFINFS_DISK_SUPERBLOCK_SECTOR, v2_sector) &&
        memcmp(v2_sector + 48U, expected_extension,
               sizeof(expected_extension)) == 0 &&
        infinfs_disk_object_store_extension_v2_validate(v2_sector),
        "preserve V2 extension across filesystem commit");

    /*
     * Inject failure into the first metadata sector.
     * The superblock must remain invalid.
     */
    failures += !check(
        infinfs_snapshot(snapshot) == INFINFS_OK,
        "capture metadata before failure test");

    failed_sector = (int)INFINFS_DISK_METADATA_START;

    failures += !check(
        infinfs_disk_commit(&disk, snapshot) ==
            INFINFS_STORAGE_ERROR,
        "propagate metadata write failure");

    failed_sector = -1;

    uint8_t superblock[INFINFS_DISK_SECTOR_SIZE];
    infinfs_disk_superblock_t decoded;

    failures += !check(
        disk_read(&disk, INFINFS_DISK_SUPERBLOCK_SECTOR,
                  superblock) &&
        !infinfs_disk_superblock_decode(superblock, &decoded),
        "failed commit leaves volume unmountable");

    failures += !check(
        infinfs_disk_commit(&disk, 0) == INFINFS_INVALID,
        "reject null snapshot");

    printf("\nDisk commit tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
