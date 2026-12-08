#include <stdio.h>
#include <string.h>

#include "disk_format.h"

static int check(int condition, const char *name)
{
    printf("%s: %s\n", condition ? "PASS" : "FAIL", name);
    return condition;
}

int main(void)
{
    int failures = 0;
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE];
    uint8_t original[INFINFS_DISK_SECTOR_SIZE];

    infinfs_disk_superblock_t source;
    infinfs_disk_superblock_t decoded;

    infinfs_disk_superblock_init(&source);

    failures += !check(
        source.magic == INFINFS_DISK_MAGIC,
        "initialize superblock");

    failures += !check(
        infinfs_disk_superblock_encode(&source, sector),
        "encode superblock");

    memcpy(original, sector, sizeof(sector));

    failures += !check(
        infinfs_disk_superblock_decode(sector, &decoded),
        "decode valid superblock");

    failures += !check(
        decoded.data_start == INFINFS_DISK_DATA_START &&
        decoded.data_sectors == INFINFS_DISK_DATA_SECTORS,
        "preserve disk geometry");

    failures += !check(
        infinfs_disk_object_store_extension_encode(sector) &&
        infinfs_disk_object_store_extension_validate(sector),
        "encode and validate object-store reservation");

    sector[56] ^= 1U;

    failures += !check(
        !infinfs_disk_object_store_extension_validate(sector),
        "reject corrupted object-store reservation");

    memcpy(sector, original, sizeof(sector));

    failures += !check(
        infinfs_disk_object_store_extension_v2_encode(sector) &&
        infinfs_disk_object_store_extension_v2_validate(sector),
        "encode and validate scalable object-store reservation");

    sector[60] ^= 1U;
    failures += !check(
        !infinfs_disk_object_store_extension_v2_validate(sector),
        "reject corrupted v2 object-store reservation");

    memcpy(sector, original, sizeof(sector));

    failures += !check(
        infinfs_disk_crc32((const uint8_t *)"123456789", 9U)
            == 0xCBF43926U,
        "CRC32 standard test vector");

    sector[20] ^= 0x01U;

    failures += !check(
        !infinfs_disk_superblock_decode(sector, &decoded),
        "reject corrupted superblock");

    memcpy(sector, original, sizeof(sector));
    source.version++;

    failures += !check(
        !infinfs_disk_superblock_encode(&source, sector),
        "reject unsupported format version");

    infinfs_disk_superblock_init(&source);

    failures += !check(
        !infinfs_disk_superblock_encode(NULL, sector),
        "reject null superblock");

    failures += !check(
        !infinfs_disk_superblock_decode(sector, NULL),
        "reject null decode destination");


    infinfs_disk_node_t node;
    infinfs_disk_node_t decoded_node;
    uint8_t record[INFINFS_DISK_NODE_SIZE];

    infinfs_disk_node_init(&node);

    failures += !check(
        infinfs_disk_node_encode(&node, record),
        "encode free metadata node");

    failures += !check(
        infinfs_disk_node_decode(record, &decoded_node) &&
        decoded_node.state == INFINFS_DISK_NODE_FREE,
        "decode free metadata node");

    infinfs_disk_node_init(&node);
    node.state = INFINFS_DISK_NODE_USED;
    node.type = INFINFS_DISK_NODE_DIRECTORY;
    memcpy(node.name, "home", 5U);

    failures += !check(
        infinfs_disk_node_encode(&node, record),
        "encode directory metadata");

    failures += !check(
        infinfs_disk_node_decode(record, &decoded_node) &&
        decoded_node.type == INFINFS_DISK_NODE_DIRECTORY &&
        strcmp(decoded_node.name, "home") == 0,
        "decode directory metadata");

    infinfs_disk_node_init(&node);
    node.state = INFINFS_DISK_NODE_USED;
    node.type = INFINFS_DISK_NODE_FILE;
    node.parent = 1U;
    memcpy(node.name, "hello.txt", 10U);
    node.size = 1000U;
    node.data_start = 0U;
    node.data_sectors = 0U;
    node.object_id[0] = 0xA5U;

    failures += !check(
        infinfs_disk_node_encode(&node, record),
        "encode file metadata");

    failures += !check(
        infinfs_disk_node_decode(record, &decoded_node) &&
        decoded_node.size == 1000U &&
        decoded_node.data_start == 0U &&
        decoded_node.data_sectors == 0U &&
        decoded_node.object_id[0] == 0xA5U,
        "decode Object Store-backed file metadata");

    record[44] ^= 0x01U;

    failures += !check(
        !infinfs_disk_node_decode(record, &decoded_node),
        "reject corrupted metadata");

    node.type = 99U;

    failures += !check(
        !infinfs_disk_node_encode(&node, record),
        "reject invalid node type");

    node.type = INFINFS_DISK_NODE_FILE;
    node.size = INFINFS_DISK_MAX_FILE_SIZE + 1U;

    failures += !check(
        !infinfs_disk_node_encode(&node, record),
        "reject oversized metadata file");

    node.size = 512U;
    node.data_start = INFINFS_DISK_DATA_START;
    node.data_sectors = 1U;

    failures += !check(
        !infinfs_disk_node_encode(&node, record),
        "reject disk extents for Object Store-backed file");

    printf("Disk format tests: %s\n",
           failures == 0 ? "PASS" : "FAIL");

    return failures == 0 ? 0 : 1;
}
