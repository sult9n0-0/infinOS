#include "object_store.h"

static infinos_object_store_persistence_t persistence;
static int persistence_enabled;
static int persistence_failed;

#if defined(INFINOS_OBJECT_STORE_HOST_TEST)
static uint64_t object_store_perf_ticks(void)
{
    return 0U;
}

static uint32_t object_store_perf_ms(uint64_t ticks)
{
    (void)ticks;
    return 0U;
}
#else
static uint64_t object_store_perf_ticks(void)
{
    uint64_t ticks;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(ticks));
    return ticks;
}

static uint32_t object_store_perf_ms(uint64_t ticks)
{
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    return frequency == 0U
        ? 0U
        : (uint32_t)((ticks * 1000ULL) / frequency);
}
#endif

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
    size_t index = 0U;
    uint32_t cursor = 0U;

    for (;;) {
        uint8_t candidate[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        int result = persistence.scan_next != NULL
            ? persistence.scan_next(&cursor, candidate, &size)
            : persistence.scan(index, candidate, &size);

        if (result == 0) return 0;
        if (result != 1 || size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE)
            return -1;

        if (bytes_equal(candidate, id, INFINOS_SHA256_DIGEST_SIZE)) {
            if (size_out != NULL) *size_out = size;
            return 1;
        }

        if (persistence.scan_next == NULL) {
            if (index == SIZE_MAX) return -1;
            ++index;
        }
    }
}

void infinos_object_store_init(void)
{
    persistence.persist = NULL;
    persistence.load = NULL;
    persistence.remove = NULL;
    persistence.scan = NULL;
    persistence.scan_next = NULL;
    persistence.scan_next_extent = NULL;
    persistence.remove_at = NULL;
    persistence.gc_begin = NULL;
    persistence.gc_remove_at = NULL;
    persistence.gc_commit = NULL;
    persistence.gc_abort = NULL;
    persistence.read = NULL;
    persistence.verify = NULL;
    persistence_enabled = 0;
    persistence_failed = 0;
}

infinos_object_status_t
infinos_object_store_init_persistent(
    const infinos_object_store_persistence_t *backend)
{
    if (backend == NULL || backend->persist == NULL ||
        backend->remove == NULL ||
        (backend->scan == NULL && backend->scan_next == NULL) ||
        backend->read == NULL)
        return INFINOS_OBJECT_INVALID;

    infinos_object_store_init();

    persistence.persist = backend->persist;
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

    size_t index = 0U;
    uint32_t cursor = 0U;

    for (;;) {
        uint8_t id[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        uint32_t extent_start = 0U;
        int result = persistence.scan_next_extent != NULL
            ? persistence.scan_next_extent(
                &cursor, &extent_start, id, &size)
            : persistence.scan_next != NULL
                ? persistence.scan_next(&cursor, id, &size)
                : persistence.scan(index, id, &size);

        if (result == 0) break;

        if (result != 1 ||
            size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
            (persistence.scan_next == NULL && index == SIZE_MAX)) {
            persistence_failed = 1;
            return INFINOS_OBJECT_INTEGRITY_ERROR;
        }

        if (persistence.scan_next == NULL) ++index;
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
    } else {
        int persist_result = persistence.persist(digest, data, size);

        if (persist_result == -2) {
            return INFINOS_OBJECT_CAPACITY;
        }

        if (persist_result != 0) {
            return INFINOS_OBJECT_IO_ERROR;
        }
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

    if (persistence.verify != NULL)
        return persistence.verify(object_id);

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
infinos_object_store_collect_detailed(
    const infinos_object_id_t *live_ids, size_t live_count,
    uint32_t *verify_ms, uint32_t *scan_remove_ms,
    infinos_object_store_gc_timing_t *timing)
{
    if (verify_ms == NULL || scan_remove_ms == NULL)
        return INFINOS_OBJECT_INVALID;

    *verify_ms = 0U;
    *scan_remove_ms = 0U;
    if (timing != NULL)
        *timing = (infinos_object_store_gc_timing_t){0};

    uint64_t scan_ticks = 0U;
    uint64_t match_ticks = 0U;
    uint64_t remove_ticks = 0U;
    uint64_t commit_ticks = 0U;

    if (live_count != 0U && live_ids == NULL)
        return INFINOS_OBJECT_INVALID;

    if (!persistence_enabled || persistence_failed)
        return INFINOS_OBJECT_IO_ERROR;

    uint64_t verify_start = object_store_perf_ticks();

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

    uint64_t verify_end = object_store_perf_ticks();
    *verify_ms = object_store_perf_ms(verify_end - verify_start);

    uint64_t scan_remove_start = object_store_perf_ticks();

    /*
     * Transactional extent removal stages all bitmap changes and commits
     * them together. Other backends retain the immediate-removal path.
     */
    int transactional =
        persistence.scan_next_extent != NULL &&
        persistence.gc_begin != NULL &&
        persistence.gc_remove_at != NULL &&
        persistence.gc_commit != NULL &&
        persistence.gc_abort != NULL;

    if (transactional && persistence.gc_begin() != 0)
        return INFINOS_OBJECT_IO_ERROR;

    size_t index = 0U;
    size_t removed_count = 0U;
    uint32_t cursor = 0U;
    uint64_t phase_start = 0U;

    for (;;) {
        uint8_t id[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        uint32_t extent_start = 0U;
        int result;
        phase_start = object_store_perf_ticks();

        if (persistence.scan_next_extent != NULL) {
            result = persistence.scan_next_extent(
                &cursor, &extent_start, id, &size);
        } else if (persistence.scan_next != NULL) {
            result = persistence.scan_next(&cursor, id, &size);
        } else {
            result = persistence.scan(index, id, &size);
        }
        scan_ticks += object_store_perf_ticks() - phase_start;

        if (result == 0)
            break;

        if (result != 1 ||
            size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE) {
            if (transactional)
                persistence.gc_abort();
            return INFINOS_OBJECT_IO_ERROR;
        }

        int live = 0;
        phase_start = object_store_perf_ticks();
        for (size_t i = 0U; i < live_count; ++i) {
            if (bytes_equal(id, live_ids[i],
                            INFINOS_SHA256_DIGEST_SIZE)) {
                live = 1;
                break;
            }
        }
        match_ticks += object_store_perf_ticks() - phase_start;

        if (live) {
            if (persistence.scan_next_extent == NULL &&
                persistence.scan_next == NULL) {
                if (index == SIZE_MAX) {
                    if (transactional)
                        persistence.gc_abort();
                    return INFINOS_OBJECT_IO_ERROR;
                }
                ++index;
            }
        } else if (transactional) {
            phase_start = object_store_perf_ticks();
            int remove_status =
                removed_count == SIZE_MAX
                    ? -1
                    : persistence.gc_remove_at(extent_start, id);
            remove_ticks += object_store_perf_ticks() - phase_start;

            if (remove_status != 0) {
                persistence.gc_abort();
                return INFINOS_OBJECT_IO_ERROR;
            }
            ++removed_count;
        } else if (
            persistence.scan_next_extent != NULL &&
            persistence.remove_at != NULL) {
            phase_start = object_store_perf_ticks();
            int remove_status =
                persistence.remove_at(extent_start, id);
            remove_ticks += object_store_perf_ticks() - phase_start;

            if (remove_status != 0)
                return INFINOS_OBJECT_IO_ERROR;
        } else {
            phase_start = object_store_perf_ticks();
            int remove_status = persistence.remove(id);
            remove_ticks += object_store_perf_ticks() - phase_start;

            if (remove_status != 0)
                return INFINOS_OBJECT_IO_ERROR;
        }
    }

    if (transactional) {
        phase_start = object_store_perf_ticks();
        int commit_status = persistence.gc_commit();
        commit_ticks += object_store_perf_ticks() - phase_start;

        if (commit_status != 0)
            return INFINOS_OBJECT_IO_ERROR;
    }

    if (timing != NULL) {
        timing->scan_ms = object_store_perf_ms(scan_ticks);
        timing->match_ms = object_store_perf_ms(match_ticks);
        timing->remove_ms = object_store_perf_ms(remove_ticks);
        timing->commit_ms = object_store_perf_ms(commit_ticks);
    }

    *scan_remove_ms =
        object_store_perf_ms(
            object_store_perf_ticks() - scan_remove_start);

    return INFINOS_OBJECT_OK;
}

infinos_object_status_t
infinos_object_store_collect(
    const infinos_object_id_t *live_ids, size_t live_count,
    uint32_t *verify_ms, uint32_t *scan_remove_ms)
{
    return infinos_object_store_collect_detailed(
        live_ids, live_count, verify_ms, scan_remove_ms, NULL);
}

size_t infinos_object_store_count(void)
{
    if (!persistence_enabled || persistence_failed)
        return 0U;

    size_t count = 0U;
    size_t index = 0U;
    uint32_t cursor = 0U;

    for (;;) {
        uint8_t id[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        int result = persistence.scan_next != NULL
            ? persistence.scan_next(&cursor, id, &size)
            : persistence.scan(index, id, &size);

        if (result == 0) return count;
        if (result != 1 ||
            size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
            count == SIZE_MAX ||
            (persistence.scan_next == NULL && index == SIZE_MAX))
            return 0U;

        ++count;
        if (persistence.scan_next == NULL) ++index;
    }
}

size_t infinos_object_store_bytes_used(void)
{
    if (!persistence_enabled || persistence_failed)
        return 0U;

    size_t total = 0U;
    size_t index = 0U;
    uint32_t cursor = 0U;

    for (;;) {
        uint8_t id[INFINOS_SHA256_DIGEST_SIZE];
        size_t size = 0U;
        int result = persistence.scan_next != NULL
            ? persistence.scan_next(&cursor, id, &size)
            : persistence.scan(index, id, &size);

        if (result == 0) return total;
        if (result != 1 ||
            size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
            size > SIZE_MAX - total ||
            (persistence.scan_next == NULL && index == SIZE_MAX))
            return 0U;

        total += size;
        if (persistence.scan_next == NULL) ++index;
    }
}
