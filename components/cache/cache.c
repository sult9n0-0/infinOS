#include <stddef.h>
#include "cache.h"

#define CACHE_ENTRY_VALID 0x494E464FU

static int bytes_equal(const uint8_t *a, const uint8_t *b)
{
    for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static int key_equal(const infinos_cache_key_t *a,
                     const infinos_cache_key_t *b)
{
    return bytes_equal(a->principal, b->principal) &&
           bytes_equal(a->object_id, b->object_id);
}

void infinos_cache_init(infinos_cache_t *cache)
{
    if (cache == NULL) {
        return;
    }

    for (size_t i = 0; i < INFINOS_CACHE_MAX_ENTRIES; ++i) {
        cache->entries[i].valid = 0;
    }
}

infinos_cache_status_t infinos_cache_lookup(
    const infinos_cache_t *cache,
    const infinos_cache_key_t *key)
{
    if (cache == NULL || key == NULL) {
        return INFINOS_CACHE_INVALID;
    }

    for (size_t i = 0; i < INFINOS_CACHE_MAX_ENTRIES; ++i) {
        const infinos_cache_entry_t *entry = &cache->entries[i];

        if (entry->valid == CACHE_ENTRY_VALID &&
            key_equal(&entry->key, key)) {
            return INFINOS_CACHE_HIT;
        }
    }

    return INFINOS_CACHE_MISS;
}

infinos_cache_status_t infinos_cache_lookup_result(
    const infinos_cache_t *cache,
    const infinos_cache_key_t *key,
    infinos_object_id_t result_id)
{
    if (cache == NULL || key == NULL || result_id == NULL) {
        return INFINOS_CACHE_INVALID;
    }

    for (size_t i = 0; i < INFINOS_CACHE_MAX_ENTRIES; ++i) {
        const infinos_cache_entry_t *entry = &cache->entries[i];

        if (entry->valid != CACHE_ENTRY_VALID ||
            !key_equal(&entry->key, key)) {
            continue;
        }

        if (infinos_object_store_verify(entry->result_id) !=
            INFINOS_OBJECT_OK) {
            return INFINOS_CACHE_MISS;
        }

        for (size_t j = 0; j < INFINOS_SHA256_DIGEST_SIZE; ++j) {
            result_id[j] = entry->result_id[j];
        }

        return INFINOS_CACHE_HIT;
    }

    return INFINOS_CACHE_MISS;
}

infinos_cache_status_t infinos_cache_insert(
    infinos_cache_t *cache,
    const infinos_cache_key_t *key,
    const infinos_object_id_t result_id)
{
    if (cache == NULL || key == NULL || result_id == NULL) {
        return INFINOS_CACHE_INVALID;
    }

    if (infinos_object_store_verify(result_id) != INFINOS_OBJECT_OK) {
        return INFINOS_CACHE_INVALID;
    }

    for (size_t i = 0; i < INFINOS_CACHE_MAX_ENTRIES; ++i) {
        infinos_cache_entry_t *entry = &cache->entries[i];

        if (entry->valid == CACHE_ENTRY_VALID &&
            key_equal(&entry->key, key)) {
            for (size_t j = 0; j < INFINOS_SHA256_DIGEST_SIZE; ++j) {
                entry->result_id[j] = result_id[j];
            }
            return INFINOS_CACHE_HIT;
        }

        if (entry->valid != CACHE_ENTRY_VALID) {
            entry->key = *key;

            for (size_t j = 0; j < INFINOS_SHA256_DIGEST_SIZE; ++j) {
                entry->result_id[j] = result_id[j];
            }

            entry->valid = CACHE_ENTRY_VALID;
            return INFINOS_CACHE_MISS;
        }
    }

    return INFINOS_CACHE_CAPACITY;
}
