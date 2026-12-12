#include "disk_commit.h"

_Static_assert(
    INFINFS_DISK_NODE_COUNT == INFINFS_MAX_NODES,
    "Disk and filesystem node counts must match");

static int valid_snapshot(
    const infinfs_restore_node_t snapshot[INFINFS_MAX_NODES])
{
    if (snapshot == 0 ||
        snapshot[0].state != INFINFS_DISK_NODE_USED ||
        snapshot[0].type != INFINFS_DISK_NODE_DIRECTORY ||
        snapshot[0].parent != 0U ||
        snapshot[0].name[0] != '/') {
        return 0;
    }

    for (uint32_t i = 0U; i < INFINFS_MAX_NODES; i++) {
        const infinfs_restore_node_t *node = &snapshot[i];

        if (node->state == INFINFS_DISK_NODE_FREE) {
            continue;
        }

        if (node->state != INFINFS_DISK_NODE_USED ||
            (node->type != INFINFS_DISK_NODE_DIRECTORY &&
             node->type != INFINFS_DISK_NODE_FILE)) {
            return 0;
        }

        if (i != 0U && node->parent >= INFINFS_MAX_NODES) {
            return 0;
        }

        if (node->size > INFINFS_DISK_MAX_FILE_SIZE) {
            return 0;
        }

        uint32_t name_length = 0U;
        while (name_length < sizeof(node->name) &&
               node->name[name_length] != '\0') {
            name_length++;
        }

        if (name_length == 0U ||
            name_length >= sizeof(node->name)) {
            return 0;
        }

        if (node->type == INFINFS_DISK_NODE_DIRECTORY &&
            node->size != 0U) {
            return 0;
        }

        if (node->type == INFINFS_DISK_NODE_FILE &&
            node->size != 0U) {
            uint8_t object_id_or = 0U;

            for (uint32_t j = 0U;
                 j < INFINFS_OBJECT_ID_SIZE; j++) {
                object_id_or |= node->object_id[j];
            }

            if (object_id_or == 0U) {
                return 0;
            }
        }
    }

    return 1;
}

static void encode_snapshot_node(
    const infinfs_restore_node_t *source,
    uint8_t record[INFINFS_DISK_NODE_SIZE])
{
    infinfs_disk_node_t node;
    infinfs_disk_node_init(&node);

    node.state = source->state;
    node.type = source->type;
    node.parent = source->parent;
    node.size = source->size;

    for (uint32_t i = 0U; i < sizeof(node.name); i++) {
        node.name[i] = source->name[i];
    }

    for (uint32_t i = 0U; i < INFINFS_OBJECT_ID_SIZE; i++) {
        node.object_id[i] = source->object_id[i];
    }

    (void)infinfs_disk_node_encode(&node, record);
}

infinfs_status_t infinfs_disk_commit(
    const infinfs_disk_io_t *disk,
    const infinfs_restore_node_t snapshot[INFINFS_MAX_NODES])
{
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE];
    uint8_t existing_sector[INFINFS_DISK_SECTOR_SIZE];
    uint8_t extension[24];
    infinfs_disk_superblock_t superblock;
    infinfs_disk_superblock_t existing_superblock;
    int preserve_extension = 0;

    if (disk == 0 || disk->read == 0 || disk->write == 0 ||
        !valid_snapshot(snapshot)) {
        return INFINFS_INVALID;
    }

    /*
     * Preserve the existing Object Store extension before invalidation.
     */
    if (!disk->read(
            disk->context,
            INFINFS_DISK_SUPERBLOCK_SECTOR,
            existing_sector)) {
        return INFINFS_STORAGE_ERROR;
    }

    int blank_volume = 1;
    for (uint32_t i = 0U; i < sizeof(existing_sector); i++) {
        if (existing_sector[i] != 0U) {
            blank_volume = 0;
            break;
        }
    }

    if (!blank_volume) {
        if (!infinfs_disk_superblock_decode(
                existing_sector, &existing_superblock) ||
            (!infinfs_disk_object_store_extension_validate(
                 existing_sector) &&
             !infinfs_disk_object_store_extension_v2_validate(
                 existing_sector))) {
            return INFINFS_STORAGE_ERROR;
        }

        for (uint32_t i = 0U; i < sizeof(extension); i++) {
            extension[i] = existing_sector[48U + i];
        }
        preserve_extension = 1;
    }

    /*
     * Invalidate the superblock first. An interrupted metadata
     * update must not be mounted as a valid filesystem.
     */
    for (uint32_t i = 0U; i < sizeof(sector); i++) {
        sector[i] = 0U;
    }

    if (!infinfs_disk_write(
            disk, INFINFS_DISK_SUPERBLOCK_SECTOR, sector)) {
        return INFINFS_STORAGE_ERROR;
    }

    uint32_t node_index = 0U;

    if (disk->write_many != 0 && disk->batch_buffer != 0) {
        /*
         * Encode the complete metadata region into the caller-owned
         * staging buffer, then submit it as one contiguous disk write.
         */
        for (uint32_t s = 0U;
             s < INFINFS_DISK_METADATA_SECTORS;
             s++) {
            uint8_t *metadata_sector =
                disk->batch_buffer +
                s * INFINFS_DISK_SECTOR_SIZE;

            for (uint32_t offset = 0U;
                 offset < INFINFS_DISK_SECTOR_SIZE;
                 offset += INFINFS_DISK_NODE_SIZE) {
                encode_snapshot_node(
                    &snapshot[node_index],
                    &metadata_sector[offset]);
                node_index++;
            }
        }

        if (!infinfs_disk_write_many(
                disk,
                INFINFS_DISK_METADATA_START,
                INFINFS_DISK_METADATA_SECTORS,
                disk->batch_buffer)) {
            return INFINFS_STORAGE_ERROR;
        }
    } else {
        /*
         * Preserve compatibility with disk providers that do not
         * support batch writes.
         */
        for (uint32_t s = 0U;
             s < INFINFS_DISK_METADATA_SECTORS;
             s++) {
            for (uint32_t offset = 0U;
                 offset < INFINFS_DISK_SECTOR_SIZE;
                 offset += INFINFS_DISK_NODE_SIZE) {
                encode_snapshot_node(
                    &snapshot[node_index],
                    &sector[offset]);
                node_index++;
            }

            if (!infinfs_disk_write(
                    disk,
                    INFINFS_DISK_METADATA_START + s,
                    sector)) {
                return INFINFS_STORAGE_ERROR;
            }
        }
    }

    /* Publish a valid superblock only after metadata is complete. */
    infinfs_disk_superblock_init(&superblock);

    if (!infinfs_disk_superblock_encode(&superblock, sector)) {
        return INFINFS_STORAGE_ERROR;
    }

    if (preserve_extension) {
        for (uint32_t i = 0U; i < sizeof(extension); i++) {
            sector[48U + i] = extension[i];
        }
    } else if (!infinfs_disk_object_store_extension_encode(sector)) {
        return INFINFS_STORAGE_ERROR;
    }

    if (!infinfs_disk_write(
            disk, INFINFS_DISK_SUPERBLOCK_SECTOR, sector)) {
        return INFINFS_STORAGE_ERROR;
    }

    return INFINFS_OK;
}
