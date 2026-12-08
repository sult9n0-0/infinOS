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


typedef struct {
    infinos_object_id_t id;
    uint8_t data[INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE];
    size_t size;
    int valid;
} fake_object_t;

static fake_object_t fake_objects[INFINOS_OBJECT_STORE_MAX_OBJECTS];
static int fake_fail_persist;
static int fake_fail_load;

static int fake_persist(const infinos_object_id_t id,
                        const uint8_t *data, size_t size)
{
    if (fake_fail_persist) {
        return -1;
    }

    size_t slot;
    for (slot = 0; slot < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++slot) {
        if (fake_objects[slot].valid &&
            memcmp(fake_objects[slot].id, id, INFINOS_SHA256_DIGEST_SIZE) == 0) {
            break;
        }
    }

    if (slot == INFINOS_OBJECT_STORE_MAX_OBJECTS) {
        for (slot = 0; slot < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++slot) {
            if (!fake_objects[slot].valid) {
                break;
            }
        }
    }

    if (slot == INFINOS_OBJECT_STORE_MAX_OBJECTS) {
        return -1;
    }

    memcpy(fake_objects[slot].id, id, INFINOS_SHA256_DIGEST_SIZE);
    if (size != 0U) {
        memcpy(fake_objects[slot].data, data, size);
    }
    fake_objects[slot].size = size;
    fake_objects[slot].valid = 1;
    return 0;
}

static int fake_load(size_t slot, infinos_object_id_t id,
                     uint8_t *data, size_t capacity, size_t *size)
{
    if (fake_fail_load || slot >= INFINOS_OBJECT_STORE_MAX_OBJECTS) {
        return -1;
    }

    if (!fake_objects[slot].valid) {
        return 0;
    }

    if (fake_objects[slot].size > capacity) {
        return -1;
    }

    memcpy(id, fake_objects[slot].id, INFINOS_SHA256_DIGEST_SIZE);
    if (fake_objects[slot].size != 0U) {
        memcpy(data, fake_objects[slot].data, fake_objects[slot].size);
    }
    *size = fake_objects[slot].size;
    return 1;
}

static infinos_object_id_t duplicate_scan_id;
static size_t duplicate_scan_count = 2U;
static const uint8_t duplicate_scan_payload[] =
    "immutable InfinOS object";

static int duplicate_scan_persist(
    const infinos_object_id_t id,
    const uint8_t *data,
    size_t size)
{
    (void)id;
    (void)data;
    (void)size;
    return 0;
}

static int duplicate_scan(
    size_t index,
    infinos_object_id_t id,
    size_t *size)
{
    if (index >= duplicate_scan_count) {
        return 0;
    }

    memcpy(id, duplicate_scan_id, sizeof(duplicate_scan_id));
    *size = sizeof(duplicate_scan_payload) - 1U;
    return 1;
}

static int duplicate_scan_read(
    const infinos_object_id_t id,
    size_t offset,
    uint8_t *buffer,
    size_t length)
{
    (void)id;

    size_t size = sizeof(duplicate_scan_payload) - 1U;

    if (offset > size || length > size - offset)
        return -1;

    memcpy(buffer, duplicate_scan_payload + offset, length);
    return 0;
}

static int corrupted_scan_read(
    const infinos_object_id_t id,
    size_t offset,
    uint8_t *buffer,
    size_t length)
{
    int result = duplicate_scan_read(
        id, offset, buffer, length);

    if (result == 0 && offset == 0U && length > 0U)
        buffer[0] ^= 0x01U;

    return result;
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


    /* Persistent backend recovery and failure tests. */
    const infinos_object_store_persistence_t backend = {
        .persist = fake_persist,
        .load = fake_load,
        .remove = NULL,
        .scan = NULL,
        .read = NULL
    };

    memset(fake_objects, 0, sizeof(fake_objects));
    fake_fail_persist = 0;
    fake_fail_load = 0;

    passed &= check(
        infinos_object_store_init_persistent(&backend) ==
            INFINOS_OBJECT_OK,
        "initialize persistent store"
    );

    passed &= check(
        infinos_object_store_put(payload, sizeof(payload), id) ==
            INFINOS_OBJECT_OK,
        "persist object before publication"
    );

    /* Simulate reboot: RAM is reset, backend contents remain. */
    passed &= check(
        infinos_object_store_init_persistent(&backend) ==
            INFINOS_OBJECT_OK &&
        infinos_object_store_count() == 1 &&
        infinos_object_store_get(id, &retrieved, &retrieved_size) ==
            INFINOS_OBJECT_OK &&
        retrieved_size == sizeof(payload) &&
        memcmp(retrieved, payload, sizeof(payload)) == 0,
        "recover object after reinitialization"
    );

    passed &= check(
        infinos_object_store_verify(id) == INFINOS_OBJECT_OK,
        "verify recovered object SHA-256"
    );

    fake_objects[0].data[0] ^= 0x01U;

    passed &= check(
        infinos_object_store_init_persistent(&backend) ==
            INFINOS_OBJECT_INTEGRITY_ERROR,
        "reject corrupted persistent object"
    );

    passed &= check(
        infinos_object_store_put(payload, sizeof(payload), duplicate_id) ==
            INFINOS_OBJECT_IO_ERROR,
        "block writes after failed recovery"
    );

    memset(fake_objects, 0, sizeof(fake_objects));
    fake_fail_persist = 1;

    passed &= check(
        infinos_object_store_init_persistent(&backend) ==
            INFINOS_OBJECT_OK &&
        infinos_object_store_put(payload, sizeof(payload), duplicate_id) ==
            INFINOS_OBJECT_IO_ERROR &&
        infinos_object_store_count() == 0,
        "failed persistence does not publish object"
    );

    fake_fail_persist = 0;
    fake_fail_load = 1;

    passed &= check(
        infinos_object_store_init_persistent(&backend) ==
            INFINOS_OBJECT_IO_ERROR &&
        infinos_object_store_put(payload, sizeof(payload), duplicate_id) ==
            INFINOS_OBJECT_IO_ERROR,
        "failed recovery blocks writes"
    );

    fake_fail_load = 0;

    const infinos_object_store_persistence_t duplicate_backend = {
        .persist = duplicate_scan_persist,
        .load = NULL,
        .remove = NULL,
        .scan = duplicate_scan,
        .read = duplicate_scan_read
    };

    memcpy(duplicate_scan_id, id, sizeof(duplicate_scan_id));

    passed &= check(
        infinos_object_store_init_persistent(&duplicate_backend) ==
            INFINOS_OBJECT_INTEGRITY_ERROR,
        "reject duplicate IDs during persistent recovery"
    );

    duplicate_scan_count = 1U;

    const infinos_object_store_persistence_t corrupted_backend = {
        .persist = duplicate_scan_persist,
        .load = NULL,
        .remove = NULL,
        .scan = duplicate_scan,
        .read = corrupted_scan_read
    };

    passed &= check(
        infinos_object_store_init_persistent(&corrupted_backend) ==
            INFINOS_OBJECT_INTEGRITY_ERROR,
        "reject corrupted payload during persistent recovery"
    );

    infinos_object_store_init();

    return passed ? 0 : 1;
}
