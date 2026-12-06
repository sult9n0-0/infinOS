#ifndef INFINFS_DISK_MOUNT_H
#define INFINFS_DISK_MOUNT_H

#include "disk_io.h"
#include "filesystem.h"

infinfs_status_t infinfs_disk_mount(
    const infinfs_disk_io_t *disk);

#endif
