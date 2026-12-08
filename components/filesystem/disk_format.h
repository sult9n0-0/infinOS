#ifndef INFINFS_DISK_FORMAT_H
#define INFINFS_DISK_FORMAT_H

#include <stdint.h>

#include "disk_layout.h"

#define INFINFS_DISK_MAGIC              0x494E4653U
#define INFINFS_DISK_VERSION             2U

#define INFINFS_DISK_EXTENSION_OFFSET       48U
#define INFINFS_DISK_EXTENSION_MAGIC        0x494E4F53U
#define INFINFS_DISK_EXTENSION_VERSION      1U
#define INFINFS_DISK_EXTENSION_V2_VERSION 2U
#define INFINFS_DISK_EXTENSION_CRC_OFFSET   68U

#define INFINFS_DISK_SECTOR_SIZE         512U
#define INFINFS_DISK_TOTAL_SECTORS       524288U

#define INFINFS_DISK_SUPERBLOCK_SECTOR   0U

#define INFINFS_DISK_METADATA_START      1U
#define INFINFS_DISK_METADATA_SECTORS    16U
#define INFINFS_DISK_NODE_COUNT          64U
#define INFINFS_DISK_NODE_SIZE           128U

#define INFINFS_DISK_BITMAP_START        17U
#define INFINFS_DISK_BITMAP_SECTORS      128U

#define INFINFS_DISK_DATA_START          145U
#define INFINFS_DISK_DATA_SECTORS \
    (INFINFS_DISK_TOTAL_SECTORS - INFINFS_DISK_DATA_START - 1U)

#define INFINFS_DISK_MAX_FILE_SIZE       4096U
#define INFINFS_DISK_SECTORS_PER_FILE \
    (INFINFS_DISK_MAX_FILE_SIZE / INFINFS_DISK_SECTOR_SIZE)

#define INFINFS_DISK_NODE_FREE       0U
#define INFINFS_DISK_NODE_USED       1U

#define INFINFS_DISK_NODE_DIRECTORY  1U
#define INFINFS_DISK_NODE_FILE       2U

#define INFINFS_DISK_NODE_CHECKSUM_OFFSET 124U

typedef struct {
    uint32_t state;
    uint32_t type;
    uint32_t parent;
    char name[32];
    uint32_t size;
    uint32_t data_start;
    uint32_t data_sectors;
    uint8_t object_id[32];
    uint8_t reserved[36];
    uint32_t checksum;
} infinfs_disk_node_t;

void infinfs_disk_node_init(infinfs_disk_node_t *node);

int infinfs_disk_node_encode(
    const infinfs_disk_node_t *node,
    uint8_t record[INFINFS_DISK_NODE_SIZE]);

int infinfs_disk_node_decode(
    const uint8_t record[INFINFS_DISK_NODE_SIZE],
    infinfs_disk_node_t *node);

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t sector_size;
    uint32_t total_sectors;
    uint32_t metadata_start;
    uint32_t metadata_sectors;
    uint32_t bitmap_start;
    uint32_t bitmap_sectors;
    uint32_t data_start;
    uint32_t data_sectors;
    uint32_t node_count;
    uint32_t checksum;
} infinfs_disk_superblock_t;

void infinfs_disk_superblock_init(
    infinfs_disk_superblock_t *superblock);

int infinfs_disk_superblock_encode(
    const infinfs_disk_superblock_t *superblock,
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE]);

int infinfs_disk_superblock_decode(
    const uint8_t sector[INFINFS_DISK_SECTOR_SIZE],
    infinfs_disk_superblock_t *superblock);

int infinfs_disk_object_store_extension_encode(
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE]);

int infinfs_disk_object_store_extension_validate(
    const uint8_t sector[INFINFS_DISK_SECTOR_SIZE]);

int infinfs_disk_object_store_extension_v2_encode(
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE]);

int infinfs_disk_object_store_extension_v2_validate(
    const uint8_t sector[INFINFS_DISK_SECTOR_SIZE]);

uint32_t infinfs_disk_crc32(
    const uint8_t *data, uint32_t size);

#endif
