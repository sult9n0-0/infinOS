#include "object_store.h"

static infinos_object_store_persistence_t persistence;
static int persistence_enabled;
static int persistence_failed;

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        if (a[i] != b[i])
            return 0;
    return 1;
}

/* 1 = found, 0 = absent, -1 = backend error. */
static int find_object(const uint8_t *id, size_t *size_out)
{
    for (size_t index = 0; ; ++index) {
        uint8_t candidate[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        int result = persistence.scan(index, candidate, &size);

        if (result == 0)
            return 0;
        if (result != 1 || size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE)
            return -1;

        if (bytes_equal(candidate, id, INFINOS_SHA256_DIGEST_SIZE)) {
            if (size_out != NULL)
                *size_out = size;
            return 1;
        }

        if (index == SIZE_MAX)
            return -1;
    }
}

void infinos_object_store_init(void)
{
    persistence.persist = NULL;
    persistence.load = NULL;
    persistence.remove = NULL;
    persistence.scan = NULL;
    persistence.read = NULL;
    persistence_enabled = 0;
    persistence_failed = 0;
}

infinos_object_status_t
infinos_object_store_init_persistent(
    const infinos_object_store_persistence_t *backend)
{
    if (backend == NULL || backend->persist == NULL ||
        backend->remove == NULL || backend->scan == NULL ||
        backend->read == NULL)
        return INFINOS_OBJECT_INVALID;

    infinos_object_store_init();

    persistence.persist = backend->persist;
    persistence.remove = backend->remove;
    persistence.scan = backend->scan;
    persistence.read = backend->read;
    persistence_enabled = 1;

    for (size_t index = 0; ; ++index) {
        uint8_t id[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        int result = persistence.scan(index, id, &size);

        if (result == 0)
            break;

        if (result != 1 ||
            size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
            index == SIZE_MAX) {
            persistence_failed = 1;
            return INFINOS_OBJECT_INTEGRITY_ERROR;
        }
    }

    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_put(const void *data, size_t size,
                         infinos_object_id_t object_id)
{
    if (object_id == NULL || (data == NULL && size != 0U) ||
        size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE)
        return INFINOS_OBJECT_INVALID;

    if (!persistence_enabled || persistence_failed)
        return INFINOS_OBJECT_IO_ERROR;

    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];
    infinos_sha256(data, size, digest);

    size_t existing_size = 0U;
    int existing = find_object(digest, &existing_size);

    if (existing < 0)
        return INFINOS_OBJECT_IO_ERROR;

    if (existing == 1) {
        if (existing_size != size)
            return INFINOS_OBJECT_INTEGRITY_ERROR;

        infinos_object_status_t status =
            infinos_object_store_verify(digest);
        if (status != INFINOS_OBJECT_OK)
            return status;
    } else if (persistence.persist(digest, data, size) != 0) {
        return INFINOS_OBJECT_IO_ERROR;
    }

    for (size_t i = 0; i < sizeof(digest); ++i)
        object_id[i] = digest[i];

    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_read(const infinos_object_id_t object_id,
                          size_t offset, uint8_t *buffer,
                          size_t length, size_t *object_size)
{
    if (object_size != NULL)
        *object_size = 0U;

    if (object_id == NULL || object_size == NULL ||
        (length != 0U && buffer == NULL))
        return INFINOS_OBJECT_INVALID;

    if (!persistence_enabled || persistence_failed)
        return INFINOS_OBJECT_IO_ERROR;

    size_t size = 0U;
    int found = find_object(object_id, &size);

    if (found < 0)
        return INFINOS_OBJECT_IO_ERROR;
    if (found == 0)
        return INFINOS_OBJECT_NOT_FOUND;
    if (offset > size)
        return INFINOS_OBJECT_INVALID;

    *object_size = size;

    size_t amount = size - offset;
    if (amount > length)
        amount = length;

    if (amount != 0U &&
        persistence.read(object_id, offset, buffer, amount) != 0)
        return INFINOS_OBJECT_IO_ERROR;

    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_verify(const infinos_object_id_t object_id)
{
    if (object_id == NULL)
        return INFINOS_OBJECT_INVALID;

    if (!persistence_enabled || persistence_failed)
        return INFINOS_OBJECT_IO_ERROR;

    size_t size = 0U;
    int found = find_object(object_id, &size);

    if (found < 0)
        return INFINOS_OBJECT_IO_ERROR;
    if (found == 0)
        return INFINOS_OBJECT_NOT_FOUND;

    infinos_sha256_context_t hash;
    infinos_sha256_init(&hash);

    uint8_t chunk[512];
    size_t offset = 0U;

    while (offset < size) {
        size_t amount = size - offset;
        if (amount > sizeof(chunk))
            amount = sizeof(chunk);

        if (persistence.read(object_id, offset, chunk, amount) != 0)
            return INFINOS_OBJECT_IO_ERROR;

        infinos_sha256_update(&hash, chunk, amount);
        offset += amount;
    }

    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];
    infinos_sha256_final(&hash, digest);

    return bytes_equal(digest, object_id, sizeof(digest))
        ? INFINOS_OBJECT_OK
        : INFINOS_OBJECT_INTEGRITY_ERROR;
}

infinos_object_status_t
infinos_object_store_remove(const infinos_object_id_t object_id)
{
    if (object_id == NULL)
        return INFINOS_OBJECT_INVALID;

    if (!persistence_enabled || persistence_failed)
        return INFINOS_OBJECT_IO_ERROR;

    int found = find_object(object_id, NULL);

    if (found < 0)
        return INFINOS_OBJECT_IO_ERROR;
    if (found == 0)
        return INFINOS_OBJECT_NOT_FOUND;

    return persistence.remove(object_id) == 0
        ? INFINOS_OBJECT_OK
        : INFINOS_OBJECT_IO_ERROR;
}

infinos_object_status_t
infinos_object_store_collect(
    const infinos_object_id_t *live_ids, size_t live_count)
{
    if (live_count != 0U && live_ids == NULL)
        return INFINOS_OBJECT_INVALID;

    if (!persistence_enabled || persistence_failed)
        return INFINOS_OBJECT_IO_ERROR;

    for (size_t i = 0; i < live_count; ++i) {
        infinos_object_status_t status =
            infinos_object_store_verify(live_ids[i]);
        if (status != INFINOS_OBJECT_OK)
            return status;

        for (size_t j = 0; j < i; ++j) {
            if (bytes_equal(live_ids[i], live_ids[j],
                            INFINOS_SHA256_DIGEST_SIZE))
                return INFINOS_OBJECT_INVALID;
        }
    }

    /* Removing an entry shifts the packed scan index, so don't advance. */
    for (size_t index = 0; ; ) {
        uint8_t id[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        int result = persistence.scan(index, id, &size);

        if (result == 0)
            break;
        if (result != 1 ||
            size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE)
            return INFINOS_OBJECT_IO_ERROR;

        int live = 0;
        for (size_t i = 0; i < live_count; ++i) {
            if (bytes_equal(id, live_ids[i],
                            INFINOS_SHA256_DIGEST_SIZE)) {
                live = 1;
                break;
            }
        }

        if (live) {
            if (index == SIZE_MAX)
                return INFINOS_OBJECT_IO_ERROR;
            ++index;
        } else if (persistence.remove(id) != 0) {
            return INFINOS_OBJECT_IO_ERROR;
        }
    }

    return INFINOS_OBJECT_OK;
}

size_t infinos_object_store_count(void)
{
    if (!persistence_enabled || persistence_failed)
        return 0U;

    size_t count = 0U;
    for (size_t index = 0; ; ++index) {
        uint8_t id[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        int result = persistence.scan(index, id, &size);

        if (result == 0)
            return count;
        if (result != 1 ||
            size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
            count == SIZE_MAX || index == SIZE_MAX)
            return 0U;

        ++count;
    }
}

size_t infinos_object_store_bytes_used(void)
{
    if (!persistence_enabled || persistence_failed)
        return 0U;

    size_t total = 0U;
    for (size_t index = 0; ; ++index) {
        uint8_t id[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        int result = persistence.scan(index, id, &size);

        if (result == 0)
            return total;
        if (result != 1 ||
            size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
            size > SIZE_MAX - total || index == SIZE_MAX)
            return 0U;

        total += size;
    }
}
