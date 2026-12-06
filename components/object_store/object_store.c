#include "object_store.h"

#define OBJECT_PUBLISHED 0x494E464FU

typedef struct {
    uint8_t data[INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE];
    infinos_object_id_t id;
    size_t size;
    uint32_t published;
} object_slot_t;

typedef struct {
    object_slot_t slots[INFINOS_OBJECT_STORE_MAX_OBJECTS];
    size_t object_count;
} object_store_state_t;

/* Private backing storage: only this implementation can name its fields. */
static object_store_state_t object_store;
static infinos_object_store_persistence_t persistence;
static int persistence_enabled;
static int persistence_failed;

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static void bytes_copy(uint8_t *destination,
                       const uint8_t *source,
                       size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        destination[i] = source[i];
    }
}

static int find_object(const uint8_t *object_id)
{
    for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++i) {
        const object_slot_t *slot = &object_store.slots[i];

        if (slot->published == OBJECT_PUBLISHED &&
            bytes_equal(slot->id, object_id, INFINOS_SHA256_DIGEST_SIZE)) {
            return (int)i;
        }
    }

    return -1;
}

void infinos_object_store_init(void)
{
    object_store.object_count = 0;
    persistence_enabled = 0;
    persistence_failed = 0;

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++i) {
        object_store.slots[i].size = 0;
        object_store.slots[i].published = 0;
    }
}

infinos_object_status_t
infinos_object_store_init_persistent(
    const infinos_object_store_persistence_t *backend)
{
    if (backend == NULL ||
        backend->persist == NULL ||
        backend->load == NULL) {
        return INFINOS_OBJECT_INVALID;
    }

    infinos_object_store_init();
    persistence = *backend;
    persistence_enabled = 1;

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++i) {
        object_slot_t *slot = &object_store.slots[i];
        size_t size = 0U;

        int result = persistence.load(
            i, slot->id, slot->data,
            INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE, &size);

        if (result == 0) {
            continue;
        }

        if (result != 1) {
            infinos_object_store_init();
            persistence_failed = 1;
            return INFINOS_OBJECT_IO_ERROR;
        }

        if (size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
            find_object(slot->id) >= 0) {
            infinos_object_store_init();
            persistence_failed = 1;
            return INFINOS_OBJECT_INTEGRITY_ERROR;
        }

        uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];
        infinos_sha256(slot->data, size, digest);

        if (!bytes_equal(digest, slot->id,
                         INFINOS_SHA256_DIGEST_SIZE)) {
            infinos_object_store_init();
            persistence_failed = 1;
            return INFINOS_OBJECT_INTEGRITY_ERROR;
        }

        slot->size = size;
        slot->published = OBJECT_PUBLISHED;
        object_store.object_count++;
    }

    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_put(const void *data,
                         size_t size,
                         infinos_object_id_t object_id)
{
    if (object_id == NULL ||
        (data == NULL && size != 0U) ||
        size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE) {
        return INFINOS_OBJECT_INVALID;
    }

    if (persistence_failed) {
        return INFINOS_OBJECT_IO_ERROR;
    }

    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];
    infinos_sha256(data, size, digest);

    int existing = find_object(digest);

    if (existing >= 0) {
        const object_slot_t *slot = &object_store.slots[existing];

        if (slot->size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
            slot->size != size ||
            !bytes_equal(slot->data, (const uint8_t *)data, size)) {
            return INFINOS_OBJECT_INTEGRITY_ERROR;
        }

        bytes_copy(object_id, digest, INFINOS_SHA256_DIGEST_SIZE);
        return INFINOS_OBJECT_OK;
    }

    if (object_store.object_count >= INFINOS_OBJECT_STORE_MAX_OBJECTS) {
        return INFINOS_OBJECT_CAPACITY;
    }

    size_t free_slot = INFINOS_OBJECT_STORE_MAX_OBJECTS;

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++i) {
        if (object_store.slots[i].published != OBJECT_PUBLISHED) {
            free_slot = i;
            break;
        }
    }

    if (free_slot == INFINOS_OBJECT_STORE_MAX_OBJECTS) {
        return INFINOS_OBJECT_CAPACITY;
    }

    object_slot_t *slot = &object_store.slots[free_slot];

    if (size != 0U) {
        bytes_copy(slot->data, (const uint8_t *)data, size);
    }

    bytes_copy(slot->id, digest, INFINOS_SHA256_DIGEST_SIZE);
    slot->size = size;

    if (persistence_enabled &&
        persistence.persist(digest, slot->data, size) != 0) {
        slot->size = 0U;
        return INFINOS_OBJECT_IO_ERROR;
    }

    /* Publish only after durable persistence succeeds. */
    slot->published = OBJECT_PUBLISHED;
    object_store.object_count++;

    bytes_copy(object_id, digest, INFINOS_SHA256_DIGEST_SIZE);
    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_get(const infinos_object_id_t object_id,
                         const uint8_t **data,
                         size_t *size)
{
    if (data != NULL) {
        *data = NULL;
    }
    if (size != NULL) {
        *size = 0;
    }

    if (object_id == NULL || data == NULL || size == NULL) {
        return INFINOS_OBJECT_INVALID;
    }

    int index = find_object(object_id);

    if (index < 0) {
        return INFINOS_OBJECT_NOT_FOUND;
    }

    const object_slot_t *slot = &object_store.slots[index];

    if (slot->size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
        slot->published != OBJECT_PUBLISHED) {
        return INFINOS_OBJECT_INTEGRITY_ERROR;
    }

    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];
    infinos_sha256(slot->data, slot->size, digest);

    if (!bytes_equal(digest, slot->id, INFINOS_SHA256_DIGEST_SIZE)) {
        return INFINOS_OBJECT_INTEGRITY_ERROR;
    }

    *data = slot->data;
    *size = slot->size;
    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_verify(const infinos_object_id_t object_id)
{
    const uint8_t *data;
    size_t size;

    infinos_object_status_t status =
        infinos_object_store_get(object_id, &data, &size);

    (void)data;
    (void)size;
    return status;
}

size_t infinos_object_store_count(void)
{
    return object_store.object_count;
}

size_t infinos_object_store_bytes_used(void)
{
    size_t total = 0U;

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++i) {
        const object_slot_t *slot = &object_store.slots[i];

        if (slot->published == OBJECT_PUBLISHED) {
            total += slot->size;
        }
    }

    return total;
}
