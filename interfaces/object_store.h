#ifndef INFINOS_OBJECT_STORE_H
#define INFINOS_OBJECT_STORE_H

#include <stddef.h>
#include <stdint.h>
#include "sha256.h"

#define INFINOS_OBJECT_STORE_MAX_OBJECTS 16U
#define INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE 65536U

typedef uint8_t infinos_object_id_t[INFINOS_SHA256_DIGEST_SIZE];

typedef enum {
    INFINOS_OBJECT_OK = 0,
    INFINOS_OBJECT_INVALID = 1,
    INFINOS_OBJECT_NOT_FOUND = 2,
    INFINOS_OBJECT_CAPACITY = 3,
    INFINOS_OBJECT_INTEGRITY_ERROR = 4,
    INFINOS_OBJECT_IO_ERROR = 5
} infinos_object_status_t;

/*
 * Persistent backend contract:
 * persist() must durably commit the complete object before returning 0.
 * load() returns 1 for an object, 0 for an empty slot, and -1 on error.
 */
typedef struct {
    int (*persist)(const infinos_object_id_t object_id,
                   const uint8_t *data,
                   size_t size);

    int (*load)(size_t slot,
                infinos_object_id_t object_id,
                uint8_t *data,
                size_t capacity,
                size_t *size);
    int (*remove)(const infinos_object_id_t object_id);

    /*
     * V2 disk-backed access.
     * scan: 1 = object found, 0 = end, -1 = error.
     */
    int (*scan)(size_t index,
                infinos_object_id_t object_id,
                size_t *size);

    /*
     * Optional physical-sector iterator.
     * cursor is caller-owned and advances past each returned extent.
     * Returns 1 = found, 0 = end, -1 = error.
     */
    int (*scan_next)(uint32_t *sector_cursor,
                     infinos_object_id_t object_id,
                     size_t *size);

    int (*read)(const infinos_object_id_t object_id,
                size_t offset,
                uint8_t *buffer,
                size_t length);

    /* Optional direct, full-object integrity verification. */
    infinos_object_status_t (*verify)(
        const infinos_object_id_t object_id);
} infinos_object_store_persistence_t;

/*
 * This API controls one private store instance.
 * Its backing slots and metadata are not exposed to callers.
 */
void infinos_object_store_init(void);

infinos_object_status_t
infinos_object_store_init_persistent(
    const infinos_object_store_persistence_t *persistence);

infinos_object_status_t
infinos_object_store_put(const void *data,
                         size_t size,
                         infinos_object_id_t object_id);

infinos_object_status_t
infinos_object_store_get(const infinos_object_id_t object_id,
                         const uint8_t **data,
                         size_t *size);

infinos_object_status_t
infinos_object_store_read(const infinos_object_id_t object_id,
                          size_t offset,
                          uint8_t *buffer,
                          size_t length,
                          size_t *object_size);

infinos_object_status_t
infinos_object_store_remove(const infinos_object_id_t object_id);

infinos_object_status_t
infinos_object_store_collect(
    const infinos_object_id_t *live_ids, size_t live_count,
    uint32_t *verify_ms, uint32_t *scan_remove_ms);

infinos_object_status_t
infinos_object_store_verify(const infinos_object_id_t object_id);

size_t infinos_object_store_count(void);
size_t infinos_object_store_bytes_used(void);

#endif
