#ifndef INFINOS_CACHE_H
#define INFINOS_CACHE_H

#include <stdint.h>
#include "sha256.h"
#include "object_store.h"

#define INFINOS_CACHE_MAX_ENTRIES 16U

typedef enum {
    INFINOS_CACHE_MISS = 0,
    INFINOS_CACHE_HIT = 1,
    INFINOS_CACHE_INVALID = 2,
    INFINOS_CACHE_CAPACITY = 3
} infinos_cache_status_t;

typedef struct {
    uint8_t principal[INFINOS_SHA256_DIGEST_SIZE];
    infinos_object_id_t object_id;
} infinos_cache_key_t;

typedef struct {
    infinos_cache_key_t key;
    infinos_object_id_t result_id;
    uint32_t valid;
} infinos_cache_entry_t;

typedef struct {
    infinos_cache_entry_t entries[INFINOS_CACHE_MAX_ENTRIES];
} infinos_cache_t;

void infinos_cache_init(infinos_cache_t *cache);

infinos_cache_status_t infinos_cache_lookup(
    const infinos_cache_t *cache,
    const infinos_cache_key_t *key);

infinos_cache_status_t infinos_cache_lookup_result(
    const infinos_cache_t *cache,
    const infinos_cache_key_t *key,
    infinos_object_id_t result_id);

infinos_cache_status_t infinos_cache_insert(
    infinos_cache_t *cache,
    const infinos_cache_key_t *key,
    const infinos_object_id_t result_id);

#endif
