#include <stdio.h>
#include <string.h>

#include "disk_mount.h"
#include "disk_format.h"

#define TEST_DISK_SECTORS \
    (1U + INFINFS_DISK_METADATA_SECTORS)

static uint8_t memory_disk[
    TEST_DISK_SECTORS * INFINFS_DISK_SECTOR_SIZE];

static int failed_sector = -1;

static int backend_read(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (sector >= TEST_DISK_SECTORS ||
        (int)sector == failed_sector) {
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

    if (sector >= TEST_DISK_SECTORS) {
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

static int build_valid_disk(void)
{
    infinfs_disk_superblock_t superblock;
    infinfs_disk_node_t node;
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE];

    memset(memory_disk, 0, sizeof(memory_disk));

    infinfs_disk_superblock_init(&superblock);

    if (!infinfs_disk_superblock_encode(
            &superblock, memory_disk)) {
        return 0;
    }

    for (uint32_t i = 0U;
         i < INFINFS_DISK_NODE_COUNT;
         i++) {

        infinfs_disk_node_init(&node);

        if (i == 0U) {
            node.state = INFINFS_DISK_NODE_USED;
            node.type = INFINFS_DISK_NODE_DIRECTORY;
            node.parent = 0U;
            memcpy(node.name, "/", sizeof("/"));
        } else if (i == 1U) {
            node.state = INFINFS_DISK_NODE_USED;
            node.type = INFINFS_DISK_NODE_DIRECTORY;
            node.parent = 0U;
            memcpy(node.name, "home", sizeof("home"));
        } else if (i == 2U) {
            node.state = INFINFS_DISK_NODE_USED;
            node.type = INFINFS_DISK_NODE_FILE;
            node.parent = 1U;
            memcpy(node.name, "hello.txt", sizeof("hello.txt"));
            node.size = 17U;
            memset(node.object_id, 0x5A,
                   sizeof(node.object_id));
        }

        uint32_t sector_index =
            i / (INFINFS_DISK_SECTOR_SIZE /
                 INFINFS_DISK_NODE_SIZE);

        uint32_t offset =
            (i % (INFINFS_DISK_SECTOR_SIZE /
                  INFINFS_DISK_NODE_SIZE)) *
            INFINFS_DISK_NODE_SIZE;

        if (!infinfs_disk_node_encode(&node, sector)) {
            return 0;
        }

        memcpy(
            &memory_disk[
                (INFINFS_DISK_METADATA_START + sector_index) *
                INFINFS_DISK_SECTOR_SIZE + offset],
            sector,
            INFINFS_DISK_NODE_SIZE);
    }

    return 1;
}

static int install_sentinel_namespace(void)
{
    infinfs_restore_node_t nodes[INFINFS_MAX_NODES] = {0};

    nodes[0].state = 1U;
    nodes[0].type = INFINFS_DIRECTORY;
    nodes[0].parent = 0U;
    memcpy(nodes[0].name, "/", sizeof("/"));

    nodes[1].state = 1U;
    nodes[1].type = INFINFS_DIRECTORY;
    nodes[1].parent = 0U;
    memcpy(nodes[1].name, "sentinel", sizeof("sentinel"));

    return infinfs_restore(nodes) == INFINFS_OK;
}

static int sentinel_exists(void)
{
    infinfs_entry_t entries[INFINFS_MAX_NODES];
    size_t count = 0U;

    if (infinfs_list("/", entries,
                     INFINFS_MAX_NODES, &count) != INFINFS_OK) {
        return 0;
    }

    for (size_t i = 0U; i < count; i++) {
        if (strcmp(entries[i].name, "sentinel") == 0) {
            return 1;
        }
    }

    return 0;
}

int main(void)
{
    int failures = 0;
    uint8_t object_id[INFINFS_OBJECT_ID_SIZE];
    size_t file_size = 0U;

    infinfs_disk_io_t disk = {
        .context = memory_disk,
        .read = backend_read,
        .write = backend_write
    };

    failures += !check(
        build_valid_disk(),
        "construct valid in-memory disk");

    failures += !check(
        infinfs_disk_mount(&disk) == INFINFS_OK,
        "mount valid disk metadata");

    failures += !check(
        infinfs_lookup("/home/hello.txt",
                       object_id, &file_size) == INFINFS_OK &&
        file_size == 17U &&
        object_id[0] == 0x5AU &&
        object_id[INFINFS_OBJECT_ID_SIZE - 1U] == 0x5AU,
        "restore file metadata and Object Store ID");

    /* A corrupt superblock must not replace the current namespace. */
    failures += !check(
        install_sentinel_namespace(),
        "install namespace before superblock failure");

    memory_disk[20] ^= 0x01U;

    failures += !check(
        infinfs_disk_mount(&disk) == INFINFS_INVALID,
        "reject corrupted superblock");

    failures += !check(
        sentinel_exists(),
        "preserve namespace after superblock failure");

    memory_disk[20] ^= 0x01U;

    /* Corrupt the third metadata record. */
    failures += !check(
        install_sentinel_namespace(),
        "install namespace before metadata failure");

    memory_disk[
        INFINFS_DISK_METADATA_START *
        INFINFS_DISK_SECTOR_SIZE +
        2U * INFINFS_DISK_NODE_SIZE + 44U] ^= 0x01U;

    failures += !check(
        infinfs_disk_mount(&disk) == INFINFS_INVALID,
        "reject corrupted metadata record");

    failures += !check(
        sentinel_exists(),
        "preserve namespace after metadata failure");

    memory_disk[
        INFINFS_DISK_METADATA_START *
        INFINFS_DISK_SECTOR_SIZE +
        2U * INFINFS_DISK_NODE_SIZE + 44U] ^= 0x01U;

    /* Simulate a backend failure while reading metadata sector 1. */
    failures += !check(
        install_sentinel_namespace(),
        "install namespace before read failure");

    failed_sector = (int)INFINFS_DISK_METADATA_START;

    failures += !check(
        infinfs_disk_mount(&disk) == INFINFS_STORAGE_ERROR,
        "propagate metadata read failure");

    failures += !check(
        sentinel_exists(),
        "preserve namespace after read failure");

    failed_sector = -1;

    failures += !check(
        infinfs_disk_mount(NULL) == INFINFS_INVALID,
        "reject null disk");

    printf("\nDisk mount tests: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
