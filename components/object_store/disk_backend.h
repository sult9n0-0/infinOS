#ifndef INFINOS_OBJECT_STORE_DISK_BACKEND_H
#define INFINOS_OBJECT_STORE_DISK_BACKEND_H

#include <stdint.h>
#include "object_store.h"
#include "disk_layout.h"

#define INFINOS_OBJECT_STORE_DISK_START_SECTOR \
    INFIN_DISK_OBJECT_STORE_START_SECTOR
#define INFINOS_OBJECT_STORE_DISK_SLOT_COUNT \
    INFIN_DISK_OBJECT_STORE_SLOT_COUNT
#define INFINOS_OBJECT_STORE_DISK_SECTORS_PER_SLOT \
    INFIN_DISK_OBJECT_STORE_SECTORS_PER_SLOT
#define INFINOS_OBJECT_STORE_DISK_METADATA_SIZE 512U
#define INFINOS_OBJECT_STORE_DISK_DATA_SECTORS 128U

typedef int (*infinos_object_store_sector_read_fn)(
    uint64_t sector, uint8_t buffer[512]);

typedef int (*infinos_object_store_sector_write_fn)(
    uint64_t sector, const uint8_t buffer[512]);

typedef int (*infinos_object_store_sector_write_many_fn)(
    uint64_t first_sector,
    uint32_t sector_count,
    const uint8_t *buffer);

typedef int (*infinos_object_store_sector_read_many_fn)(
    uint64_t first_sector,
    uint32_t sector_count,
    uint8_t *buffer);

/*
 * Configure a sector-backed persistence provider.
 * No sectors are accessed by this function.
 */
int infinos_object_store_disk_backend_init(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence);

int infinos_object_store_disk_backend_init_with_batch(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    infinos_object_store_sector_write_many_fn write_many,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence);

int infinos_object_store_disk_backend_init_with_batch_io(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    infinos_object_store_sector_read_many_fn read_many,
    infinos_object_store_sector_write_many_fn write_many,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence);

#endif
