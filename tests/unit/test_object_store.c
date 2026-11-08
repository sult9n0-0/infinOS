#include <stdio.h>
#include <string.h>

#include "object_store.h"

static int check(int condition, const char *name)
{
    if (!condition) {
        printf("FAIL: %s\n", name);
        return 0;
    }

    printf("PASS: %s\n", name);
    return 1;
}

int main(void)
{
    int passed = 1;
    infinos_object_id_t id;
    infinos_object_id_t duplicate_id;
    const uint8_t *retrieved = NULL;
    size_t retrieved_size = 0;

    static const char payload[] = "immutable InfinOS object";

    infinos_object_store_init();

    passed &= check(
        infinos_object_store_count() == 0,
        "new store starts empty"
    );

    passed &= check(
        infinos_object_store_put(payload, sizeof(payload), id) ==
            INFINOS_OBJECT_OK,
        "publish object"
    );

    passed &= check(
        infinos_object_store_count() == 1,
        "publication increments object count"
    );

    passed &= check(
        infinos_object_store_get(id, &retrieved, &retrieved_size) ==
            INFINOS_OBJECT_OK &&
        retrieved_size == sizeof(payload) &&
        memcmp(retrieved, payload, sizeof(payload)) == 0,
        "retrieve published object"
    );

    passed &= check(
        infinos_object_store_verify(id) == INFINOS_OBJECT_OK,
        "verify published object digest"
    );

    passed &= check(
        infinos_object_store_put(
            payload, sizeof(payload), duplicate_id
        ) == INFINOS_OBJECT_OK &&
        memcmp(id, duplicate_id, sizeof(id)) == 0 &&
        infinos_object_store_count() == 1,
        "identical publication is idempotent"
    );

    passed &= check(
        infinos_object_store_get(
            (const uint8_t[INFINOS_SHA256_DIGEST_SIZE]){0},
            &retrieved, &retrieved_size
        ) == INFINOS_OBJECT_NOT_FOUND,
        "unknown object ID is rejected"
    );

    passed &= check(
        infinos_object_store_put(NULL, 1, duplicate_id) ==
            INFINOS_OBJECT_INVALID,
        "reject null non-empty payload"
    );

    passed &= check(
        infinos_object_store_put(
            payload,
            INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE + 1U,
            duplicate_id
        ) == INFINOS_OBJECT_INVALID,
        "reject oversized object"
    );

    passed &= check(
        infinos_object_store_put(NULL, 0, duplicate_id) ==
            INFINOS_OBJECT_OK,
        "publish empty object"
    );

    retrieved = (const uint8_t *)1;
    retrieved_size = 99;

    passed &= check(
        infinos_object_store_get(
            duplicate_id, &retrieved, &retrieved_size
        ) == INFINOS_OBJECT_OK &&
        retrieved != NULL &&
        retrieved_size == 0,
        "retrieve empty object"
    );

    /* Fill the remaining slots with distinct one-byte objects. */
    uint8_t value;
    for (value = 0; value < INFINOS_OBJECT_STORE_MAX_OBJECTS - 2U;
         ++value) {
        uint8_t byte = value;
        infinos_object_status_t status =
            infinos_object_store_put(&byte, 1, duplicate_id);

        if (status != INFINOS_OBJECT_OK) {
            passed &= check(0, "fill remaining object slots");
            break;
        }
    }

    passed &= check(
        infinos_object_store_count() ==
            INFINOS_OBJECT_STORE_MAX_OBJECTS,
        "store reaches configured object capacity"
    );

    value = 0xFEU;
    passed &= check(
        infinos_object_store_put(&value, 1, duplicate_id) ==
            INFINOS_OBJECT_CAPACITY,
        "reject publication beyond object capacity"
    );

    /* Reinitialization clears all published entries. */
    infinos_object_store_init();

    passed &= check(
        infinos_object_store_count() == 0 &&
        infinos_object_store_verify(id) == INFINOS_OBJECT_NOT_FOUND,
        "reinitialization clears published objects"
    );

    return passed ? 0 : 1;
}
