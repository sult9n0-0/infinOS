#ifndef INFINOS_OBJECT_STORE_DISK_BACKEND_V2_H
#define INFINOS_OBJECT_STORE_DISK_BACKEND_V2_H

#include <stdint.h>
#include "object_store.h"
#include "disk_backend.h"

#define INFINOS_OBJECT_STORE_V2_BITMAP_COPIES 2U
#define INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS 3U
#define INFINOS_OBJECT_STORE_V2_METADATA_SECTORS 6U

#define INFINOS_OBJECT_STORE_V2_REGION_SECTORS \
    (INFIN_DISK_OBJECT_STORE_END_SECTOR - \
     INFIN_DISK_OBJECT_STORE_START_SECTOR)

#define INFINOS_OBJECT_STORE_V2_DATA_SECTORS \
    (INFINOS_OBJECT_STORE_V2_REGION_SECTORS - \
     INFINOS_OBJECT_STORE_V2_METADATA_SECTORS)

int infinos_object_store_disk_backend_v2_initialize_empty(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    uint64_t start_sector);

int infinos_object_store_disk_backend_v2_init(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence);

int infinos_object_store_disk_backend_v2_init_with_batch(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    infinos_object_store_sector_write_many_fn write_many,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence);

int infinos_object_store_disk_backend_v2_init_with_batch_io(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    infinos_object_store_sector_read_many_fn read_many,
    infinos_object_store_sector_write_many_fn write_many,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence);

#endif
