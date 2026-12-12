#include "disk_format.h"

#define SUPERBLOCK_FIELDS 12U
#define SUPERBLOCK_CHECKSUM_OFFSET 44U

static void put_u32_le(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16);
    dst[3] = (uint8_t)(value >> 24);
}

static uint32_t get_u32_le(const uint8_t *src)
{
    return (uint32_t)src[0]
        | ((uint32_t)src[1] << 8)
        | ((uint32_t)src[2] << 16)
        | ((uint32_t)src[3] << 24);
}

uint32_t infinfs_disk_crc32(const uint8_t *data, uint32_t size)
{
    if (data == 0) {
        return 0U;
    }

    uint32_t crc = 0xFFFFFFFFU;

    for (uint32_t i = 0U; i < size; i++) {
        crc ^= data[i];

        for (uint32_t bit = 0U; bit < 8U; bit++) {
            uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }

    return ~crc;
}

static int valid_geometry(const infinfs_disk_superblock_t *sb)
{
    return sb != 0
        && sb->magic == INFINFS_DISK_MAGIC
        && sb->version == INFINFS_DISK_VERSION
        && sb->sector_size == INFINFS_DISK_SECTOR_SIZE
        && sb->total_sectors == INFINFS_DISK_TOTAL_SECTORS
        && sb->metadata_start == INFINFS_DISK_METADATA_START
        && sb->metadata_sectors == INFINFS_DISK_METADATA_SECTORS
        && sb->bitmap_start == INFINFS_DISK_BITMAP_START
        && sb->bitmap_sectors == INFINFS_DISK_BITMAP_SECTORS
        && sb->data_start == INFINFS_DISK_DATA_START
        && sb->data_sectors == INFINFS_DISK_DATA_SECTORS
        && sb->node_count == INFINFS_DISK_NODE_COUNT;
}

static void encode_fields(
    const infinfs_disk_superblock_t *sb,
    uint8_t *sector)
{
    put_u32_le(sector + 0U, sb->magic);
    put_u32_le(sector + 4U, sb->version);
    put_u32_le(sector + 8U, sb->sector_size);
    put_u32_le(sector + 12U, sb->total_sectors);
    put_u32_le(sector + 16U, sb->metadata_start);
    put_u32_le(sector + 20U, sb->metadata_sectors);
    put_u32_le(sector + 24U, sb->bitmap_start);
    put_u32_le(sector + 28U, sb->bitmap_sectors);
    put_u32_le(sector + 32U, sb->data_start);
    put_u32_le(sector + 36U, sb->data_sectors);
    put_u32_le(sector + 40U, sb->node_count);
}

void infinfs_disk_superblock_init(
    infinfs_disk_superblock_t *sb)
{
    if (sb == 0) {
        return;
    }

    sb->magic = INFINFS_DISK_MAGIC;
    sb->version = INFINFS_DISK_VERSION;
    sb->sector_size = INFINFS_DISK_SECTOR_SIZE;
    sb->total_sectors = INFINFS_DISK_TOTAL_SECTORS;
    sb->metadata_start = INFINFS_DISK_METADATA_START;
    sb->metadata_sectors = INFINFS_DISK_METADATA_SECTORS;
    sb->bitmap_start = INFINFS_DISK_BITMAP_START;
    sb->bitmap_sectors = INFINFS_DISK_BITMAP_SECTORS;
    sb->data_start = INFINFS_DISK_DATA_START;
    sb->data_sectors = INFINFS_DISK_DATA_SECTORS;
    sb->node_count = INFINFS_DISK_NODE_COUNT;
    sb->checksum = 0U;

    uint8_t fields[SUPERBLOCK_CHECKSUM_OFFSET] = {0};
    encode_fields(sb, fields);
    sb->checksum = infinfs_disk_crc32(
        fields, SUPERBLOCK_CHECKSUM_OFFSET);
}

int infinfs_disk_object_store_extension_encode(
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE])
{
    if (sector == 0) {
        return 0;
    }

    put_u32_le(sector + 48U, INFINFS_DISK_EXTENSION_MAGIC);
    put_u32_le(sector + 52U, INFINFS_DISK_EXTENSION_VERSION);
    put_u32_le(sector + 56U, INFIN_DISK_OBJECT_STORE_START_SECTOR);
    put_u32_le(sector + 60U, INFIN_DISK_OBJECT_STORE_SLOT_COUNT);
    put_u32_le(sector + 64U, INFIN_DISK_OBJECT_STORE_SECTORS_PER_SLOT);
    put_u32_le(sector + 68U, infinfs_disk_crc32(sector + 48U, 20U));

    return 1;
}

int infinfs_disk_object_store_extension_validate(
    const uint8_t sector[INFINFS_DISK_SECTOR_SIZE])
{
    if (sector == 0 ||
        get_u32_le(sector + 48U) != INFINFS_DISK_EXTENSION_MAGIC ||
        get_u32_le(sector + 52U) != INFINFS_DISK_EXTENSION_VERSION ||
        get_u32_le(sector + 56U) != INFIN_DISK_OBJECT_STORE_START_SECTOR ||
        get_u32_le(sector + 64U) != INFIN_DISK_OBJECT_STORE_SECTORS_PER_SLOT ||
        get_u32_le(sector + 68U) != infinfs_disk_crc32(sector + 48U, 20U)) {
        return 0;
    }

    uint32_t slot_count = get_u32_le(sector + 60U);

    return slot_count == INFIN_DISK_OBJECT_STORE_SLOT_COUNT ||
           slot_count == INFIN_DISK_OBJECT_STORE_LEGACY_SLOT_COUNT;
}


int infinfs_disk_object_store_extension_v2_encode(
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE])
{
    if (sector == 0) {
        return 0;
    }

    put_u32_le(sector + 48U, INFINFS_DISK_EXTENSION_MAGIC);
    put_u32_le(sector + 52U, INFINFS_DISK_EXTENSION_V2_VERSION);
    put_u32_le(sector + 56U, INFIN_DISK_OBJECT_STORE_START_SECTOR);
    put_u32_le(sector + 60U, (INFIN_DISK_OBJECT_STORE_END_SECTOR - INFIN_DISK_OBJECT_STORE_START_SECTOR));
    put_u32_le(sector + 64U, 2U);
    put_u32_le(sector + 68U, infinfs_disk_crc32(sector + 48U, 20U));
    return 1;
}

int infinfs_disk_object_store_extension_v2_validate(
    const uint8_t sector[INFINFS_DISK_SECTOR_SIZE])
{
    return sector != 0 &&
        get_u32_le(sector + 48U) == INFINFS_DISK_EXTENSION_MAGIC &&
        get_u32_le(sector + 52U) == INFINFS_DISK_EXTENSION_V2_VERSION &&
        get_u32_le(sector + 56U) == INFIN_DISK_OBJECT_STORE_START_SECTOR &&
        get_u32_le(sector + 60U) == (INFIN_DISK_OBJECT_STORE_END_SECTOR - INFIN_DISK_OBJECT_STORE_START_SECTOR) &&
        get_u32_le(sector + 64U) == 2U &&
        get_u32_le(sector + 68U) ==
            infinfs_disk_crc32(sector + 48U, 20U);
}

int infinfs_disk_superblock_encode(
    const infinfs_disk_superblock_t *sb,
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE])
{
    if (sector == 0 || !valid_geometry(sb)) {
        return 0;
    }

    for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
        sector[i] = 0U;
    }

    encode_fields(sb, sector);

    uint32_t checksum = infinfs_disk_crc32(
        sector, SUPERBLOCK_CHECKSUM_OFFSET);

    put_u32_le(sector + SUPERBLOCK_CHECKSUM_OFFSET, checksum);

    return 1;
}

int infinfs_disk_superblock_decode(
    const uint8_t sector[INFINFS_DISK_SECTOR_SIZE],
    infinfs_disk_superblock_t *sb)
{
    if (sector == 0 || sb == 0) {
        return 0;
    }

    sb->magic = get_u32_le(sector + 0U);
    sb->version = get_u32_le(sector + 4U);
    sb->sector_size = get_u32_le(sector + 8U);
    sb->total_sectors = get_u32_le(sector + 12U);
    sb->metadata_start = get_u32_le(sector + 16U);
    sb->metadata_sectors = get_u32_le(sector + 20U);
    sb->bitmap_start = get_u32_le(sector + 24U);
    sb->bitmap_sectors = get_u32_le(sector + 28U);
    sb->data_start = get_u32_le(sector + 32U);
    sb->data_sectors = get_u32_le(sector + 36U);
    sb->node_count = get_u32_le(sector + 40U);
    sb->checksum = get_u32_le(
        sector + SUPERBLOCK_CHECKSUM_OFFSET);

    if (!valid_geometry(sb)) {
        return 0;
    }

    return sb->checksum == infinfs_disk_crc32(
        sector, SUPERBLOCK_CHECKSUM_OFFSET);
}

static int valid_node(const infinfs_disk_node_t *node)
{
    if (node == 0) {
        return 0;
    }

    if (node->state == INFINFS_DISK_NODE_FREE) {
        const uint8_t *bytes = (const uint8_t *)node;
        for (uint32_t i = 4U;
             i < INFINFS_DISK_NODE_CHECKSUM_OFFSET; i++) {
            if (bytes[i] != 0U) {
                return 0;
            }
        }
        return 1;
    }

    if (node->state != INFINFS_DISK_NODE_USED ||
        (node->type != INFINFS_DISK_NODE_DIRECTORY &&
         node->type != INFINFS_DISK_NODE_FILE)) {
        return 0;
    }

    int terminated = 0;
    for (uint32_t i = 0U; i < sizeof(node->name); i++) {
        if (node->name[i] == '\0') {
            terminated = 1;
            break;
        }
    }

    if (!terminated || node->name[0] == '\0') {
        return 0;
    }

    if (node->type == INFINFS_DISK_NODE_DIRECTORY) {
        if (node->size != 0U ||
            node->data_start != 0U ||
            node->data_sectors != 0U) {
            return 0;
        }

        for (uint32_t i = 0U; i < sizeof(node->object_id); i++) {
            if (node->object_id[i] != 0U) {
                return 0;
            }
        }
        return 1;
    }

    /*
     * File contents live in Object Store.
     * Disk metadata stores only the Object Store reference.
     */
    if (node->size > INFINFS_DISK_MAX_FILE_SIZE ||
        node->data_start != 0U ||
        node->data_sectors != 0U) {
        return 0;
    }

    return 1;
}

void infinfs_disk_node_init(infinfs_disk_node_t *node)
{
    if (node == 0) {
        return;
    }

    uint8_t *bytes = (uint8_t *)node;
    for (uint32_t i = 0U; i < sizeof(*node); i++) {
        bytes[i] = 0U;
    }

    node->state = INFINFS_DISK_NODE_FREE;
}

int infinfs_disk_node_encode(
    const infinfs_disk_node_t *node,
    uint8_t record[INFINFS_DISK_NODE_SIZE])
{
    if (record == 0 || !valid_node(node)) {
        return 0;
    }

    for (uint32_t i = 0U; i < INFINFS_DISK_NODE_SIZE; i++) {
        record[i] = 0U;
    }

    put_u32_le(record + 0U, node->state);
    put_u32_le(record + 4U, node->type);
    put_u32_le(record + 8U, node->parent);

    for (uint32_t i = 0U; i < sizeof(node->name); i++) {
        record[12U + i] = (uint8_t)node->name[i];
    }

    put_u32_le(record + 44U, node->size);
    put_u32_le(record + 48U, node->data_start);
    put_u32_le(record + 52U, node->data_sectors);

    for (uint32_t i = 0U; i < sizeof(node->object_id); i++) {
        record[56U + i] = node->object_id[i];
    }

    for (uint32_t i = 0U; i < sizeof(node->reserved); i++) {
        record[88U + i] = node->reserved[i];
    }

    put_u32_le(
        record + INFINFS_DISK_NODE_CHECKSUM_OFFSET,
        infinfs_disk_crc32(record, INFINFS_DISK_NODE_CHECKSUM_OFFSET));

    return 1;
}

int infinfs_disk_node_decode(
    const uint8_t record[INFINFS_DISK_NODE_SIZE],
    infinfs_disk_node_t *node)
{
    if (record == 0 || node == 0) {
        return 0;
    }

    uint32_t checksum = get_u32_le(
        record + INFINFS_DISK_NODE_CHECKSUM_OFFSET);

    if (checksum != infinfs_disk_crc32(
            record, INFINFS_DISK_NODE_CHECKSUM_OFFSET)) {
        return 0;
    }

    infinfs_disk_node_init(node);

    node->state = get_u32_le(record + 0U);
    node->type = get_u32_le(record + 4U);
    node->parent = get_u32_le(record + 8U);

    for (uint32_t i = 0U; i < sizeof(node->name); i++) {
        node->name[i] = (char)record[12U + i];
    }

    node->size = get_u32_le(record + 44U);
    node->data_start = get_u32_le(record + 48U);
    node->data_sectors = get_u32_le(record + 52U);

    for (uint32_t i = 0U; i < sizeof(node->object_id); i++) {
        node->object_id[i] = record[56U + i];
    }

    for (uint32_t i = 0U; i < sizeof(node->reserved); i++) {
        node->reserved[i] = record[88U + i];
    }

    node->checksum = checksum;

    if (!valid_node(node)) {
        infinfs_disk_node_init(node);
        return 0;
    }

    return 1;
}
