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
    INFINOS_OBJECT_INTEGRITY_ERROR = 4
} infinos_object_status_t;

/*
 * This API controls one private store instance.
 * Its backing slots and metadata are not exposed to callers.
 */
void infinos_object_store_init(void);

infinos_object_status_t
infinos_object_store_put(const void *data,
                         size_t size,
                         infinos_object_id_t object_id);

infinos_object_status_t
infinos_object_store_get(const infinos_object_id_t object_id,
                         const uint8_t **data,
                         size_t *size);

infinos_object_status_t
infinos_object_store_verify(const infinos_object_id_t object_id);

size_t infinos_object_store_count(void);
size_t infinos_object_store_bytes_used(void);

#endif
