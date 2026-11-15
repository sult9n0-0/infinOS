#include <assert.h>
#include <stdio.h>
#include "cache.h"

int main(void)
{
    infinos_cache_t cache;
    infinos_cache_key_t key = {0};
    infinos_cache_key_t other = {0};
    infinos_object_id_t input_id;
    infinos_object_id_t result_id;
    infinos_object_id_t returned_id;
    const uint8_t input[] = "input";
    const uint8_t result[] = "cached-result";

    infinos_object_store_init();
    infinos_cache_init(&cache);

    assert(infinos_object_store_put(input, sizeof(input),
                                    input_id) == INFINOS_OBJECT_OK);
    assert(infinos_object_store_put(result, sizeof(result),
                                    result_id) == INFINOS_OBJECT_OK);

    key.principal[0] = 1;
    for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
        key.object_id[i] = input_id[i];
    }

    assert(infinos_cache_lookup(&cache, &key) == INFINOS_CACHE_MISS);
    assert(infinos_cache_insert(&cache, &key, result_id) ==
           INFINOS_CACHE_MISS);
    assert(infinos_cache_lookup(&cache, &key) == INFINOS_CACHE_HIT);

    assert(infinos_cache_lookup_result(&cache, &key, returned_id) ==
           INFINOS_CACHE_HIT);

    for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
        assert(returned_id[i] == result_id[i]);
    }

    other = key;
    other.principal[0] = 2;
    assert(infinos_cache_lookup(&cache, &other) == INFINOS_CACHE_MISS);

    other = key;
    other.object_id[0] ^= 1U;
    assert(infinos_cache_lookup(&cache, &other) == INFINOS_CACHE_MISS);

    const uint8_t changed_input[] = "input-v2";
    infinos_object_id_t changed_id;

    assert(infinos_object_store_put(changed_input, sizeof(changed_input),
                                    changed_id) == INFINOS_OBJECT_OK);
    other = key;
    for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
        other.object_id[i] = changed_id[i];
    }
    assert(infinos_cache_lookup(&cache, &other) == INFINOS_CACHE_MISS);

    assert(infinos_cache_insert(&cache, &key, result_id) ==
           INFINOS_CACHE_HIT);

    for (uint32_t i = 1; i < INFINOS_CACHE_MAX_ENTRIES; ++i) {
        other = key;
        other.principal[0] = (uint8_t)(i + 1U);
        assert(infinos_cache_insert(&cache, &other, result_id) ==
               INFINOS_CACHE_MISS);
    }

    other = key;
    other.principal[0] = 99;
    assert(infinos_cache_insert(&cache, &other, result_id) ==
           INFINOS_CACHE_CAPACITY);

    assert(infinos_cache_lookup(NULL, &key) == INFINOS_CACHE_INVALID);
    assert(infinos_cache_insert(NULL, &key, result_id) ==
           INFINOS_CACHE_INVALID);
    assert(infinos_cache_insert(&cache, NULL, result_id) ==
           INFINOS_CACHE_INVALID);
    assert(infinos_cache_insert(&cache, &key, NULL) ==
           INFINOS_CACHE_INVALID);
    assert(infinos_cache_lookup_result(&cache, &key, NULL) ==
           INFINOS_CACHE_INVALID);

    /* Stale output object must never produce a cache HIT. */
    infinos_object_store_init();

    assert(infinos_cache_lookup_result(&cache, &key, returned_id) ==
           INFINOS_CACHE_MISS);

    puts("INFINOS|CACHE_TEST: PASS");
    return 0;
}
