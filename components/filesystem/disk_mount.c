#include "disk_mount.h"

static void restore_node_from_disk(
    const infinfs_disk_node_t *source,
    infinfs_restore_node_t *destination)
{
    destination->state = source->state;
    destination->type = source->type;
    destination->parent = source->parent;
    destination->size = source->size;

    for (uint32_t i = 0U; i < sizeof(source->name); i++) {
        destination->name[i] = source->name[i];
    }

    for (uint32_t i = 0U; i < INFINFS_OBJECT_ID_SIZE; i++) {
        destination->object_id[i] = source->object_id[i];
    }
}

infinfs_status_t infinfs_disk_mount(
    const infinfs_disk_io_t *disk)
{
    uint8_t sector[INFINFS_DISK_SECTOR_SIZE];
    infinfs_disk_superblock_t superblock;
    infinfs_disk_node_t disk_node;
    infinfs_restore_node_t restored[INFINFS_MAX_NODES] = {0};

    if (disk == 0) {
        return INFINFS_INVALID;
    }

    /* Validate the filesystem superblock. */
    if (!infinfs_disk_read(
            disk, INFINFS_DISK_SUPERBLOCK_SECTOR, sector)) {
        return INFINFS_STORAGE_ERROR;
    }

    if (!infinfs_disk_superblock_decode(sector, &superblock)) {
        return INFINFS_INVALID;
    }

    /* Read and decode all metadata records. */
    uint32_t node_index = 0U;

    for (uint32_t s = 0U;
         s < INFINFS_DISK_METADATA_SECTORS;
         s++) {

        if (!infinfs_disk_read(
                disk, INFINFS_DISK_METADATA_START + s, sector)) {
            return INFINFS_STORAGE_ERROR;
        }

        for (uint32_t offset = 0U;
             offset < INFINFS_DISK_SECTOR_SIZE;
             offset += INFINFS_DISK_NODE_SIZE) {

            if (node_index >= INFINFS_MAX_NODES) {
                return INFINFS_INVALID;
            }

            if (!infinfs_disk_node_decode(
                    &sector[offset], &disk_node)) {
                return INFINFS_INVALID;
            }

            restore_node_from_disk(
                &disk_node, &restored[node_index]);

            node_index++;
        }

        if (disk->progress != 0) {
            disk->progress(
                disk->context,
                INFINFS_DISK_PROGRESS_MOUNT,
                s + 1U,
                INFINFS_DISK_METADATA_SECTORS);
        }
    }

    if (node_index != INFINFS_MAX_NODES) {
        return INFINFS_INVALID;
    }

    /*
     * The filesystem core validates the complete namespace
     * before replacing its current state.
     */
    return infinfs_restore(restored);
}
