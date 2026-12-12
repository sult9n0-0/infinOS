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

static int persistent_scan_enabled(void)
{
    return persistence_enabled &&
           (persistence.scan != NULL ||
            persistence.scan_next != NULL) &&
           persistence.read != NULL;
}

/*
 * Returns:
 *   1 = found
 *   0 = not found
 *  -1 = backend or metadata error
 */
static int persistent_find_object(
    const infinos_object_id_t object_id,
    size_t *object_size)
{
    if (object_id == NULL) {
        return -1;
    }

    uint32_t sector_cursor = 0U;
    size_t index = 0U;

    for (;;) {
        infinos_object_id_t found_id;
        size_t found_size = 0U;
        int result;

        if (persistence.scan_next_extent != NULL) {
            result = persistence.scan_next_extent(
                &sector_cursor, NULL, found_id, &found_size);
        } else if (persistence.scan_next != NULL) {
            result = persistence.scan_next(
                &sector_cursor, found_id, &found_size);
        } else if (persistence.scan != NULL) {
            result = persistence.scan(index, found_id, &found_size);
        } else {
            return -1;
        }

        if (result == 0) {
            return 0;
        }

        if (result != 1 ||
            found_size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE) {
            return -1;
        }

        ++index;

        if (bytes_equal(
                found_id, object_id,
                INFINOS_SHA256_DIGEST_SIZE)) {
            if (object_size != NULL) {
                *object_size = found_size;
            }
            return 1;
        }
    }
}

void infinos_object_store_init(void)
{
    object_store.object_count = 0;
    persistence.verify = NULL;
    persistence.scan_next_extent = NULL;
    persistence.remove_at = NULL;
    persistence.gc_begin = NULL;
    persistence.gc_remove_at = NULL;
    persistence.gc_commit = NULL;
    persistence.gc_abort = NULL;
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
        (backend->load == NULL &&
         ((backend->scan == NULL && backend->scan_next == NULL) ||
          backend->read == NULL))) {
        return INFINOS_OBJECT_INVALID;
    }

    infinos_object_store_init();
    persistence.persist = backend->persist;
    persistence.load = backend->load;
    persistence.remove = backend->remove;
    persistence.scan = backend->scan;
    persistence.scan_next = backend->scan_next;
    persistence.scan_next_extent = backend->scan_next_extent;
    persistence.remove_at = backend->remove_at;
    persistence.gc_begin = backend->gc_begin;
    persistence.gc_remove_at = backend->gc_remove_at;
    persistence.gc_commit = backend->gc_commit;
    persistence.gc_abort = backend->gc_abort;
    persistence.read = backend->read;
    persistence.verify = backend->verify;
    persistence_enabled = 1;

    if (persistent_scan_enabled()) {
        for (size_t i = 0U; ; ++i) {
            infinos_object_id_t object_id;
            size_t size = 0U;

            int result = persistence.scan(i, object_id, &size);

            if (result == 0)
                break;

            if (result != 1 ||
                size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
                object_store.object_count == SIZE_MAX) {
                infinos_object_store_init();
                persistence_failed = 1;
                return INFINOS_OBJECT_INTEGRITY_ERROR;
            }

            for (size_t j = 0U; j < i; ++j) {
                infinos_object_id_t previous_id;
                size_t previous_size = 0U;

                int previous_result = persistence.scan(
                    j, previous_id, &previous_size);

                if (previous_result != 1 ||
                    previous_size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
                    bytes_equal(
                        previous_id, object_id,
                        INFINOS_SHA256_DIGEST_SIZE)) {
                    infinos_object_store_init();
                    persistence_failed = 1;
                    return INFINOS_OBJECT_INTEGRITY_ERROR;
                }
            }

            infinos_object_status_t verify_status =
                infinos_object_store_verify(object_id);

            if (verify_status != INFINOS_OBJECT_OK) {
                infinos_object_store_init();
                persistence_failed = 1;
                return verify_status;
            }

            object_store.object_count++;
        }
    } else {
        /* Compatibility path for legacy persistence backends. */
        for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++i) {
            object_slot_t *slot = &object_store.slots[i];
            size_t size = 0U;

            int result = persistence.load(
                i, slot->id, slot->data,
                INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE, &size);

            if (result == 0)
                continue;

            if (result < 0) {
                infinos_object_store_init();
                persistence_failed = 1;
                return INFINOS_OBJECT_IO_ERROR;
            }

            if (result != 1 ||
                size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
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

    if (persistent_scan_enabled()) {
        size_t existing_size = 0U;
        int found = persistent_find_object(digest, &existing_size);

        if (found < 0) {
            return INFINOS_OBJECT_IO_ERROR;
        }

        if (found == 1) {
            if (existing_size != size) {
                return INFINOS_OBJECT_INTEGRITY_ERROR;
            }

            uint8_t chunk[512];
            size_t offset = 0U;

            while (offset < size) {
                size_t amount = size - offset;
                if (amount > sizeof(chunk)) {
                    amount = sizeof(chunk);
                }

                if (persistence.read(
                        digest, offset, chunk, amount) != 0) {
                    return INFINOS_OBJECT_IO_ERROR;
                }

                if (!bytes_equal(
                        chunk, (const uint8_t *)data + offset, amount)) {
                    return INFINOS_OBJECT_INTEGRITY_ERROR;
                }

                offset += amount;
            }

            bytes_copy(object_id, digest, INFINOS_SHA256_DIGEST_SIZE);
            return INFINOS_OBJECT_OK;
        }

        int persist_result =
            persistence.persist(digest, (const uint8_t *)data, size);

        if (persist_result == -2) {
            return INFINOS_OBJECT_CAPACITY;
        }

        if (persist_result != 0) {
            return INFINOS_OBJECT_IO_ERROR;
        }

        object_store.object_count++;
        bytes_copy(object_id, digest, INFINOS_SHA256_DIGEST_SIZE);
        return INFINOS_OBJECT_OK;
    }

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

    if (persistence_enabled) {
        int persist_result =
            persistence.persist(digest, slot->data, size);

        if (persist_result == -2) {
            slot->size = 0U;
            return INFINOS_OBJECT_CAPACITY;
        }

        if (persist_result != 0) {
            object_id[0] = (uint8_t)(-persist_result);
            slot->size = 0U;
            return INFINOS_OBJECT_IO_ERROR;
        }
    }

    /* Publish only after durable persistence succeeds. */
    slot->published = OBJECT_PUBLISHED;
    object_store.object_count++;

    bytes_copy(object_id, digest, INFINOS_SHA256_DIGEST_SIZE);
    return INFINOS_OBJECT_OK;
}

static uint8_t legacy_get_buffer[INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE];

infinos_object_status_t
infinos_object_store_get(const infinos_object_id_t object_id,
                         const uint8_t **data,
                         size_t *size)
{
    if (data != NULL)
        *data = NULL;
    if (size != NULL)
        *size = 0U;

    if (object_id == NULL || data == NULL || size == NULL)
        return INFINOS_OBJECT_INVALID;

    size_t object_size = 0U;
    infinos_object_status_t status = infinos_object_store_read(
        object_id, 0U, legacy_get_buffer,
        sizeof(legacy_get_buffer), &object_size);

    if (status != INFINOS_OBJECT_OK)
        return status;

    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];
    infinos_sha256(legacy_get_buffer, object_size, digest);

    if (!bytes_equal(digest, object_id, INFINOS_SHA256_DIGEST_SIZE))
        return INFINOS_OBJECT_INTEGRITY_ERROR;

    *data = legacy_get_buffer;
    *size = object_size;
    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_read(const infinos_object_id_t object_id,
                          size_t offset,
                          uint8_t *buffer,
                          size_t length,
                          size_t *object_size)
{
    if (object_size != NULL)
        *object_size = 0U;

    if (object_id == NULL || object_size == NULL ||
        (length != 0U && buffer == NULL))
        return INFINOS_OBJECT_INVALID;

    size_t stored_size = 0U;
    int index = -1;

    if (persistent_scan_enabled()) {
        int found = persistent_find_object(object_id, &stored_size);
        if (found < 0)
            return INFINOS_OBJECT_IO_ERROR;
        if (found == 0)
            return INFINOS_OBJECT_NOT_FOUND;
    } else {
        index = find_object(object_id);
        if (index < 0)
            return INFINOS_OBJECT_NOT_FOUND;

        const object_slot_t *slot = &object_store.slots[index];
        if (slot->published != OBJECT_PUBLISHED ||
            slot->size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE)
            return INFINOS_OBJECT_INTEGRITY_ERROR;

        stored_size = slot->size;
    }

    *object_size = stored_size;

    if (offset > stored_size)
        return INFINOS_OBJECT_INVALID;

    size_t amount = stored_size - offset;
    if (amount > length)
        amount = length;

    if (amount == 0U)
        return INFINOS_OBJECT_OK;

    if (persistence_enabled && persistence.read != NULL) {
        if (persistence.read(object_id, offset, buffer, amount) != 0)
            return INFINOS_OBJECT_IO_ERROR;
    } else {
        const object_slot_t *slot = &object_store.slots[index];
        bytes_copy(buffer, slot->data + offset, amount);
    }

    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_verify(const infinos_object_id_t object_id)
{
    if (object_id == NULL)
        return INFINOS_OBJECT_INVALID;

    if (persistence_enabled && persistence.verify != NULL)
        return persistence.verify(object_id);

    int index = -1;

    if (!persistent_scan_enabled()) {
        index = find_object(object_id);
        if (index < 0)
            return INFINOS_OBJECT_NOT_FOUND;
    }

    size_t stored_size = 0U;

    if (persistent_scan_enabled()) {
        int found = persistent_find_object(object_id, &stored_size);
        if (found < 0)
            return INFINOS_OBJECT_IO_ERROR;
        if (found == 0)
            return INFINOS_OBJECT_NOT_FOUND;
    } else {
        const object_slot_t *slot = &object_store.slots[index];
        if (slot->published != OBJECT_PUBLISHED ||
            slot->size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE)
            return INFINOS_OBJECT_INTEGRITY_ERROR;
        stored_size = slot->size;
    }

    infinos_sha256_context_t hash;
    infinos_sha256_init(&hash);

    uint8_t chunk[512];
    size_t offset = 0U;

    while (offset < stored_size) {
        size_t amount = stored_size - offset;
        if (amount > sizeof(chunk))
            amount = sizeof(chunk);

        size_t reported_size = 0U;
        infinos_object_status_t status = infinos_object_store_read(
            object_id, offset, chunk, amount, &reported_size);

        if (status != INFINOS_OBJECT_OK)
            return status;
        if (reported_size != stored_size)
            return INFINOS_OBJECT_INTEGRITY_ERROR;

        infinos_sha256_update(&hash, chunk, amount);
        offset += amount;
    }

    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];
    infinos_sha256_final(&hash, digest);

    return bytes_equal(digest, object_id, INFINOS_SHA256_DIGEST_SIZE)
        ? INFINOS_OBJECT_OK
        : INFINOS_OBJECT_INTEGRITY_ERROR;
}

infinos_object_status_t
infinos_object_store_remove(const infinos_object_id_t object_id)
{
    if (object_id == NULL) {
        return INFINOS_OBJECT_INVALID;
    }

    if (persistence_failed) {
        return INFINOS_OBJECT_IO_ERROR;
    }

    if (persistent_scan_enabled()) {
        size_t size = 0U;
        int found = persistent_find_object(object_id, &size);

        if (found < 0)
            return INFINOS_OBJECT_IO_ERROR;
        if (found == 0)
            return INFINOS_OBJECT_NOT_FOUND;

        if (persistence.remove == NULL ||
            persistence.remove(object_id) != 0) {
            return INFINOS_OBJECT_IO_ERROR;
        }

        object_store.object_count--;
        return INFINOS_OBJECT_OK;
    }

    int index = find_object(object_id);
    if (index < 0) {
        return INFINOS_OBJECT_NOT_FOUND;
    }

    if (persistence_enabled &&
        (persistence.remove == NULL ||
         persistence.remove(object_id) != 0)) {
        return INFINOS_OBJECT_IO_ERROR;
    }

    object_slot_t *slot = &object_store.slots[index];

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE; i++) {
        slot->data[i] = 0U;
    }

    for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; i++) {
        slot->id[i] = 0U;
    }

    slot->size = 0U;
    slot->published = 0U;
    object_store.object_count--;

    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_collect(
    const infinos_object_id_t *live_ids, size_t live_count,
    uint32_t *verify_ms, uint32_t *scan_remove_ms)
{
    if (verify_ms == NULL || scan_remove_ms == NULL)
        return INFINOS_OBJECT_INVALID;

    *verify_ms = 0U;
    *scan_remove_ms = 0U;

    if ((live_count != 0U && live_ids == NULL) ||
        (!persistent_scan_enabled() &&
         live_count > INFINOS_OBJECT_STORE_MAX_OBJECTS)) {
        return INFINOS_OBJECT_INVALID;
    }

    /* Validate the complete manifest before deleting anything. */
    for (size_t i = 0; i < live_count; ++i) {
        if (infinos_object_store_verify(live_ids[i]) != INFINOS_OBJECT_OK) {
            return INFINOS_OBJECT_INTEGRITY_ERROR;
        }

        for (size_t j = 0; j < i; ++j) {
            if (bytes_equal(live_ids[i], live_ids[j],
                            INFINOS_SHA256_DIGEST_SIZE)) {
                return INFINOS_OBJECT_INVALID;
            }
        }
    }

    if (persistent_scan_enabled()) {
        size_t index = 0U;
        uint32_t sector_cursor = 0U;

        for (;;) {
            infinos_object_id_t object_id;
            size_t object_size = 0U;

            int result;

            uint32_t extent_start = 0U;

            if (persistence.scan_next_extent != NULL) {
                result = persistence.scan_next_extent(
                    &sector_cursor, &extent_start,
                    object_id, &object_size);
            } else if (persistence.scan_next != NULL) {
                result = persistence.scan_next(
                    &sector_cursor, object_id, &object_size);
            } else {
                result = persistence.scan(
                    index, object_id, &object_size);
            }

            if (result == 0)
                break;
            if (result != 1)
                return INFINOS_OBJECT_IO_ERROR;

            int live = 0;
            for (size_t i = 0U; i < live_count; ++i) {
                if (bytes_equal(
                        object_id, live_ids[i],
                        INFINOS_SHA256_DIGEST_SIZE)) {
                    live = 1;
                    break;
                }
            }

            if (live) {
                if (persistence.scan_next == NULL)
                    ++index;
                continue;
            }

            int remove_result;

            if (persistence.scan_next_extent != NULL &&
                persistence.remove_at != NULL) {
                remove_result = persistence.remove_at(
                    extent_start, object_id);
            } else {
                remove_result = persistence.remove == NULL
                    ? -1 : persistence.remove(object_id);
            }

            if (remove_result != 0)
                return INFINOS_OBJECT_IO_ERROR;

            object_store.object_count--;

            /*
             * scan_next already advanced beyond the physical extent.
             * Legacy ordinal scan deliberately does not advance here.
             */
        }

        return INFINOS_OBJECT_OK;
    }

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++i) {
        object_slot_t *slot = &object_store.slots[i];

        if (slot->published != OBJECT_PUBLISHED) {
            continue;
        }

        int live = 0;
        for (size_t j = 0; j < live_count; ++j) {
            if (bytes_equal(slot->id, live_ids[j],
                            INFINOS_SHA256_DIGEST_SIZE)) {
                live = 1;
                break;
            }
        }

        if (!live) {
            infinos_object_status_t status =
                infinos_object_store_remove(slot->id);
            if (status != INFINOS_OBJECT_OK) {
                return status;
            }
        }
    }

    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_collect_detailed(
    const infinos_object_id_t *live_ids, size_t live_count,
    uint32_t *verify_ms, uint32_t *scan_remove_ms,
    infinos_object_store_gc_timing_t *timing)
{
    if (timing != NULL)
        *timing = (infinos_object_store_gc_timing_t){0};

    return infinos_object_store_collect(
        live_ids, live_count, verify_ms, scan_remove_ms);
}

size_t infinos_object_store_count(void)
{
    return object_store.object_count;
}

size_t infinos_object_store_bytes_used(void)
{
    size_t total = 0U;

    if (persistent_scan_enabled()) {
        for (size_t index = 0U; ; ++index) {
            infinos_object_id_t object_id;
            size_t size = 0U;

            int result = persistence.scan(index, object_id, &size);

            if (result == 0)
                return total;
            if (result != 1 ||
                size > (size_t)-1 - total) {
                return 0U;
            }

            total += size;
        }
    }

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_MAX_OBJECTS; ++i) {
        const object_slot_t *slot = &object_store.slots[i];

        if (slot->published == OBJECT_PUBLISHED) {
            total += slot->size;
        }
    }

    return total;
}
