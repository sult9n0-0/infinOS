#ifndef INFINFS_DISK_COMMIT_H
#define INFINFS_DISK_COMMIT_H

#include "disk_io.h"
#include "filesystem.h"

infinfs_status_t infinfs_disk_commit(
    const infinfs_disk_io_t *disk,
    const infinfs_restore_node_t snapshot[INFINFS_MAX_NODES]);

#endif
