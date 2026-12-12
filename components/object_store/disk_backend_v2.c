#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "disk_backend_v2.h"
#include "disk_format.h"

#define V2_BITMAP_MAGIC 0x494F424DU
#define V2_BITMAP_VERSION 1U
#define V2_BITMAP_BYTES ((INFINOS_OBJECT_STORE_V2_DATA_SECTORS + 7U) / 8U)
#define V2_BITMAP_HEADER_SIZE 32U
#define V2_BITMAP_CRC_OFFSET 24U
#define V2_EXTENT_MAGIC 0x494F4258U
#define V2_EXTENT_VERSION 1U
#define V2_HEADER_CRC_OFFSET 508U

static infinos_object_store_sector_read_fn v2_read;
static infinos_object_store_sector_write_fn v2_write;
static infinos_object_store_sector_read_many_fn v2_read_many;
static infinos_object_store_sector_write_many_fn v2_write_many;
static uint64_t v2_start;
static uint8_t v2_payload_buffer[
    INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE];
static uint8_t v2_bitmap[V2_BITMAP_BYTES];
static uint8_t v2_header_bitmap[V2_BITMAP_BYTES];
static uint32_t v2_generation;
static unsigned v2_active_copy;
static int v2_failed;

static uint8_t v2_gc_previous_bitmap[V2_BITMAP_BYTES];
static uint8_t v2_gc_previous_headers[V2_BITMAP_BYTES];
static uint32_t v2_gc_previous_generation;
static unsigned v2_gc_previous_active_copy;
static int v2_gc_active;

static uint32_t v2_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFU;

    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8U; ++bit) {
            uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }

    return ~crc;
}

static uint32_t v2_get32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void v2_put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static uint64_t v2_data_sector(uint32_t index)
{
    return v2_start +
           INFINOS_OBJECT_STORE_V2_METADATA_SECTORS +
           index;
}

static int v2_write_payload(
    uint64_t first_sector,
    uint32_t sector_count,
    const uint8_t *buffer)
{
    if (buffer == NULL || sector_count == 0U) {
        return -1;
    }

    if (v2_write_many != NULL) {
        return v2_write_many(
            first_sector, sector_count, buffer);
    }

    for (uint32_t i = 0U; i < sector_count; ++i) {
        if (v2_write(
                first_sector + i,
                buffer + (size_t)i * 512U) != 0) {
            return -1;
        }
    }

    return 0;
}

static int v2_bit_get(uint32_t index)
{
    return (v2_bitmap[index >> 3] >> (index & 7U)) & 1U;
}

static void v2_bit_set(uint32_t index, int allocated)
{
    uint8_t mask = (uint8_t)(1U << (index & 7U));

    if (allocated) {
        v2_bitmap[index >> 3] |= mask;
    } else {
        v2_bitmap[index >> 3] &= (uint8_t)~mask;
    }
}

#define V2_COPY_BYTES \
    (INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS * 512U)

static int v2_load_copy(
    unsigned copy,
    uint8_t bitmap[V2_BITMAP_BYTES],
    uint8_t headers[V2_BITMAP_BYTES],
    uint32_t *generation)
{
    uint8_t buffer[V2_COPY_BYTES];

    if (copy >= INFINOS_OBJECT_STORE_V2_BITMAP_COPIES) {
        return 0;
    }

    uint64_t sector = v2_start +
        copy * INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS;

    if (v2_read_many != NULL) {
        if (v2_read_many(
                sector,
                INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS,
                buffer) != 0) {
            return 0;
        }
    } else {
        for (unsigned i = 0U;
             i < INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS; ++i) {
            if (v2_read(
                    sector + i,
                    buffer + i * 512U) != 0) {
                return 0;
            }
        }
    }

    uint32_t stored_crc = v2_get32(buffer + V2_BITMAP_CRC_OFFSET);
    v2_put32(buffer + V2_BITMAP_CRC_OFFSET, 0U);

    if (v2_get32(buffer) != V2_BITMAP_MAGIC ||
        v2_get32(buffer + 4U) != V2_BITMAP_VERSION ||
        v2_get32(buffer + 12U) != INFINOS_OBJECT_STORE_V2_DATA_SECTORS ||
        v2_get32(buffer + 16U) != V2_BITMAP_BYTES ||
        v2_crc32(buffer, sizeof(buffer)) != stored_crc) {
        return 0;
    }

    for (size_t i = 20U; i < V2_BITMAP_HEADER_SIZE; ++i) {
        if ((i < V2_BITMAP_CRC_OFFSET ||
             i >= V2_BITMAP_CRC_OFFSET + 4U) &&
            buffer[i] != 0U) {
            return 0;
        }
    }

    size_t used = V2_BITMAP_HEADER_SIZE + 2U * V2_BITMAP_BYTES;
    for (size_t i = used; i < sizeof(buffer); ++i) {
        if (buffer[i] != 0U) {
            return 0;
        }
    }

    *generation = v2_get32(buffer + 8U);
    if (*generation == 0U) {
        return 0;
    }

    memcpy(bitmap, buffer + V2_BITMAP_HEADER_SIZE, V2_BITMAP_BYTES);
    memcpy(headers, buffer + V2_BITMAP_HEADER_SIZE + V2_BITMAP_BYTES,
           V2_BITMAP_BYTES);

    if ((bitmap[V2_BITMAP_BYTES - 1U] & 0xFCU) != 0U ||
        (headers[V2_BITMAP_BYTES - 1U] & 0xFCU) != 0U) {
        return 0;
    }

    return 1;
}

static int v2_recover_bitmap(void)
{
    uint8_t first[V2_BITMAP_BYTES], second[V2_BITMAP_BYTES];
    uint8_t first_headers[V2_BITMAP_BYTES];
    uint8_t second_headers[V2_BITMAP_BYTES];
    uint32_t first_generation = 0U, second_generation = 0U;

    int first_valid = v2_load_copy(
        0U, first, first_headers, &first_generation);
    int second_valid = v2_load_copy(
        1U, second, second_headers, &second_generation);

    if (!first_valid && !second_valid) {
        return 0;
    }

    if (first_valid && second_valid &&
        first_generation == second_generation) {
        if (memcmp(first, second, sizeof(first)) != 0 ||
            memcmp(first_headers, second_headers,
                   sizeof(first_headers)) != 0) {
            return 0;
        }
    }

    if (second_valid &&
        (!first_valid || second_generation > first_generation)) {
        memcpy(v2_bitmap, second, sizeof(v2_bitmap));
        memcpy(v2_header_bitmap, second_headers,
               sizeof(v2_header_bitmap));
        v2_generation = second_generation;
        v2_active_copy = 1U;
    } else {
        memcpy(v2_bitmap, first, sizeof(v2_bitmap));
        memcpy(v2_header_bitmap, first_headers,
               sizeof(v2_header_bitmap));
        v2_generation = first_generation;
        v2_active_copy = 0U;
    }

    return 1;
}

static int v2_commit_bitmap_from(
    const uint8_t previous_bitmap[V2_BITMAP_BYTES],
    const uint8_t previous_headers[V2_BITMAP_BYTES],
    uint32_t previous_generation)
{
    uint8_t buffer[V2_COPY_BYTES];
    uint8_t expected_bitmap[V2_BITMAP_BYTES];
    uint8_t expected_headers[V2_BITMAP_BYTES];
    unsigned target = 1U - v2_active_copy;

    if (v2_failed || previous_bitmap == NULL ||
        previous_headers == NULL) {
        return 0;
    }

    if (v2_generation == UINT32_MAX) {
        v2_failed = 1;
        return 0;
    }

    uint32_t expected_generation = v2_generation + 1U;

    memcpy(expected_bitmap, v2_bitmap, sizeof(expected_bitmap));
    memcpy(expected_headers, v2_header_bitmap,
           sizeof(expected_headers));

    memset(buffer, 0, sizeof(buffer));
    v2_put32(buffer, V2_BITMAP_MAGIC);
    v2_put32(buffer + 4U, V2_BITMAP_VERSION);
    v2_put32(buffer + 8U, expected_generation);
    v2_put32(buffer + 12U, INFINOS_OBJECT_STORE_V2_DATA_SECTORS);
    v2_put32(buffer + 16U, V2_BITMAP_BYTES);

    memcpy(buffer + V2_BITMAP_HEADER_SIZE,
           expected_bitmap, sizeof(expected_bitmap));
    memcpy(buffer + V2_BITMAP_HEADER_SIZE + V2_BITMAP_BYTES,
           expected_headers, sizeof(expected_headers));

    v2_put32(buffer + V2_BITMAP_CRC_OFFSET, 0U);
    v2_put32(buffer + V2_BITMAP_CRC_OFFSET,
             v2_crc32(buffer, sizeof(buffer)));

    uint64_t sector = v2_start +
        target * INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS;

    if (v2_write_many != NULL) {
        (void)v2_write_many(
            sector,
            INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS,
            buffer);
    } else {
        for (unsigned i = 0U;
             i < INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS; ++i) {
            if (v2_write(
                    sector + i,
                    buffer + i * 512U) != 0) {
                break;
            }
        }
    }

    uint8_t verified[V2_BITMAP_BYTES];
    uint8_t verified_headers[V2_BITMAP_BYTES];
    uint32_t verified_generation = 0U;

    if (v2_load_copy(target, verified, verified_headers,
                     &verified_generation) &&
        verified_generation == expected_generation &&
        memcmp(verified, expected_bitmap,
               sizeof(expected_bitmap)) == 0 &&
        memcmp(verified_headers, expected_headers,
               sizeof(expected_headers)) == 0) {
        v2_generation = verified_generation;
        v2_active_copy = target;
        return 1;
    }

    /*
     * Readback failed or disagreed. Recover from both durable
     * copies before deciding whether the commit actually happened.
     */
    if (v2_recover_bitmap()) {
        if (v2_generation == expected_generation &&
            memcmp(v2_bitmap, expected_bitmap,
                   sizeof(expected_bitmap)) == 0 &&
            memcmp(v2_header_bitmap, expected_headers,
                   sizeof(expected_headers)) == 0) {
            return 1;
        }

        if (v2_generation == previous_generation &&
            memcmp(v2_bitmap, previous_bitmap,
                   V2_BITMAP_BYTES) == 0 &&
            memcmp(v2_header_bitmap, previous_headers,
                   V2_BITMAP_BYTES) == 0) {
            /* The previous durable state is known and can be rolled back. */
            return 0;
        }
    }

    v2_failed = 1;
    return 0;
}

/*
 * Compatibility wrapper for existing non-transactional callers.
 * GC will use v2_commit_bitmap_from() with its pre-mutation snapshot.
 */
static int v2_commit_bitmap(void)
{
    uint8_t previous_bitmap[V2_BITMAP_BYTES];
    uint8_t previous_headers[V2_BITMAP_BYTES];

    memcpy(previous_bitmap, v2_bitmap, sizeof(previous_bitmap));
    memcpy(previous_headers, v2_header_bitmap,
           sizeof(previous_headers));

    return v2_commit_bitmap_from(
        previous_bitmap, previous_headers, v2_generation);
}

static int v2_header_bit_get(uint32_t index)
{
    return (v2_header_bitmap[index >> 3] >> (index & 7U)) & 1U;
}

static void v2_header_bit_set(uint32_t index, int present)
{
    uint8_t mask = (uint8_t)(1U << (index & 7U));

    if (present) {
        v2_header_bitmap[index >> 3] |= mask;
    } else {
        v2_header_bitmap[index >> 3] &= (uint8_t)~mask;
    }
}

static int v2_find_free_extent(uint32_t needed, uint32_t *first)
{
    if (needed == 0U ||
        needed > INFINOS_OBJECT_STORE_V2_DATA_SECTORS ||
        first == NULL) {
        return 0;
    }

    uint32_t run = 0U;

    for (uint32_t i = 0U;
         i < INFINOS_OBJECT_STORE_V2_DATA_SECTORS; ++i) {
        if (!v2_bit_get(i)) {
            ++run;
            if (run == needed) {
                *first = i + 1U - needed;
                return 1;
            }
        } else {
            run = 0U;
        }
    }

    return 0;
}

static int v2_reserve_extent(uint32_t first, uint32_t count)
{
    if (count == 0U ||
        first >= INFINOS_OBJECT_STORE_V2_DATA_SECTORS ||
        count > INFINOS_OBJECT_STORE_V2_DATA_SECTORS - first) {
        return 0;
    }

    for (uint32_t i = 0U; i < count; ++i) {
        if (v2_bit_get(first + i)) {
            return 0;
        }
    }

    for (uint32_t i = 0U; i < count; ++i) {
        v2_bit_set(first + i, 1);
    }

    if (!v2_commit_bitmap()) {
        /*
         * Recovery either restored the previous free map or poisoned
         * the backend because the durable state could not be established.
         */
        return 0;
    }

    return 1;
}

static void v2_release_extent(uint32_t first, uint32_t count)
{
    v2_header_bit_set(first, 0);

    for (uint32_t i = 0U; i < count; ++i) {
        v2_bit_set(first + i, 0);
    }

    if (!v2_commit_bitmap()) {
        /*
         * Release was not confirmed. Keep the extent reserved in
         * memory rather than risk reusing possibly allocated sectors.
         */
        for (uint32_t i = 0U; i < count; ++i) {
            v2_bit_set(first + i, 1);
        }
    }
}

static int v2_read_header(
    uint32_t index,
    uint8_t header[512],
    uint32_t *size,
    uint32_t *sectors,
    infinos_object_id_t object_id)
{
    if (index >= INFINOS_OBJECT_STORE_V2_DATA_SECTORS ||
        !v2_bit_get(index) ||
        v2_read(v2_data_sector(index), header) != 0) {
        return 0;
    }

    uint32_t stored_crc = v2_get32(header + V2_HEADER_CRC_OFFSET);
    v2_put32(header + V2_HEADER_CRC_OFFSET, 0U);

    int valid =
        v2_get32(header) == V2_EXTENT_MAGIC &&
        v2_get32(header + 4U) == V2_EXTENT_VERSION &&
        v2_get32(header + 16U) == index &&
        v2_crc32(header, 512U) == stored_crc;

    v2_put32(header + V2_HEADER_CRC_OFFSET, stored_crc);

    if (!valid) {
        return 0;
    }

    uint32_t object_size = v2_get32(header + 8U);
    uint32_t extent_sectors = v2_get32(header + 12U);

    uint32_t expected =
        1U + (object_size + 511U) / 512U;

    if (object_size == 0U ||
        object_size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
        extent_sectors != expected ||
        extent_sectors > INFINOS_OBJECT_STORE_V2_DATA_SECTORS - index) {
        return 0;
    }

    for (uint32_t i = 0U; i < extent_sectors; ++i) {
        if (!v2_bit_get(index + i)) {
            return 0;
        }
    }

    if (size != NULL) {
        *size = object_size;
    }
    if (sectors != NULL) {
        *sectors = extent_sectors;
    }
    if (object_id != NULL) {
        memcpy(object_id, header + 20U, sizeof(infinos_object_id_t));
    }

    return 1;
}

static int v2_scan_objects(
    size_t requested,
    infinos_object_id_t object_id,
    size_t *size)
{
    if (v2_failed) {
        return -1;
    }

    size_t found = 0U;
    uint8_t covered[V2_BITMAP_BYTES] = {0};

    for (uint32_t index = 0U;
         index < INFINOS_OBJECT_STORE_V2_DATA_SECTORS; ++index) {
        if (!v2_header_bit_get(index)) {
            continue;
        }

        uint8_t header[512];
        uint32_t object_size = 0U;
        uint32_t extent_sectors = 0U;
        infinos_object_id_t id;

        if (!v2_read_header(index, header, &object_size,
                            &extent_sectors, id)) {
            return -1;
        }

        for (uint32_t i = 0U; i < extent_sectors; ++i) {
            uint32_t sector = index + i;
            uint8_t mask = (uint8_t)(1U << (sector & 7U));

            if ((covered[sector >> 3] & mask) != 0U ||
                (i != 0U && v2_header_bit_get(sector))) {
                return -1;
            }

            covered[sector >> 3] |= mask;
        }

        if (found == requested) {
            if (object_id != NULL) {
                memcpy(object_id, id, sizeof(id));
            }
            if (size != NULL) {
                *size = object_size;
            }
            return 1;
        }

        ++found;
    }

    return 0;
}

/*
 * Enumerate objects in physical-sector order.
 *
 * The cursor belongs to the caller, so independent enumerations
 * do not share iterator state. Advancing past the entire validated
 * extent also makes removal of the returned object safe.
 */
static int v2_scan_next_extent(
    uint32_t *sector_cursor,
    uint32_t *extent_start,
    infinos_object_id_t object_id,
    size_t *size)
{
    if (v2_failed || sector_cursor == NULL) {
        return -1;
    }

    if (*sector_cursor > INFINOS_OBJECT_STORE_V2_DATA_SECTORS) {
        return -1;
    }

    uint32_t index = *sector_cursor;

    while (index < INFINOS_OBJECT_STORE_V2_DATA_SECTORS) {
        if (!v2_header_bit_get(index)) {
            ++index;
            continue;
        }

        uint8_t header[512];
        uint32_t object_size = 0U;
        uint32_t extent_sectors = 0U;
        infinos_object_id_t id;

        if (!v2_read_header(index, header, &object_size,
                            &extent_sectors, id)) {
            return -1;
        }

        /* No other object header may occur inside this extent. */
        for (uint32_t i = 1U; i < extent_sectors; ++i) {
            if (v2_header_bit_get(index + i)) {
                return -1;
            }
        }

        *sector_cursor = index + extent_sectors;

        if (extent_start != NULL)
            *extent_start = index;

        if (object_id != NULL) {
            memcpy(object_id, id, sizeof(id));
        }

        if (size != NULL) {
            *size = object_size;
        }

        return 1;
    }

    *sector_cursor = INFINOS_OBJECT_STORE_V2_DATA_SECTORS;
    return 0;
}

static int v2_scan_next(
    uint32_t *sector_cursor,
    infinos_object_id_t object_id,
    size_t *size)
{
    return v2_scan_next_extent(
        sector_cursor, NULL, object_id, size);
}

static void v2_write_header(
    uint8_t header[512],
    uint32_t index,
    uint32_t size,
    uint32_t sectors,
    const infinos_object_id_t object_id)
{
    memset(header, 0, 512U);
    v2_put32(header, V2_EXTENT_MAGIC);
    v2_put32(header + 4U, V2_EXTENT_VERSION);
    v2_put32(header + 8U, size);
    v2_put32(header + 12U, sectors);
    v2_put32(header + 16U, index);
    memcpy(header + 20U, object_id, sizeof(infinos_object_id_t));
    v2_put32(header + V2_HEADER_CRC_OFFSET, 0U);
    v2_put32(header + V2_HEADER_CRC_OFFSET,
             v2_crc32(header, 512U));
}

static infinos_object_status_t v2_verify_object(
    const infinos_object_id_t object_id)
{
    if (object_id == NULL)
        return INFINOS_OBJECT_INVALID;
    if (v2_failed)
        return INFINOS_OBJECT_IO_ERROR;

    uint8_t header[512];
    uint8_t sector[512];
    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];

    for (uint32_t index = 0U;
         index < INFINOS_OBJECT_STORE_V2_DATA_SECTORS; ++index) {
        if (!v2_header_bit_get(index))
            continue;

        uint32_t size = 0U, sectors = 0U;
        infinos_object_id_t id;

        if (!v2_read_header(index, header, &size, &sectors, id))
            return INFINOS_OBJECT_IO_ERROR;

        if (memcmp(id, object_id, sizeof(id)) != 0)
            continue;

        infinos_sha256_context_t hash;
        infinos_sha256_init(&hash);

        size_t remaining = size;

        for (uint32_t i = 1U; i < sectors; ++i) {
            if (v2_read(v2_data_sector(index + i), sector) != 0)
                return INFINOS_OBJECT_IO_ERROR;

            size_t amount = remaining < sizeof(sector)
                ? remaining : sizeof(sector);

            infinos_sha256_update(&hash, sector, amount);
            remaining -= amount;
        }

        infinos_sha256_final(&hash, digest);

        return memcmp(digest, object_id, sizeof(digest)) == 0
            ? INFINOS_OBJECT_OK
            : INFINOS_OBJECT_INTEGRITY_ERROR;
    }

    return INFINOS_OBJECT_NOT_FOUND;
}

static int v2_read_object(
    const infinos_object_id_t object_id,
    size_t offset,
    uint8_t *buffer,
    size_t length)
{
    if (v2_failed || object_id == NULL ||
        (buffer == NULL && length != 0U)) {
        return -1;
    }

    for (uint32_t index = 0U;
         index < INFINOS_OBJECT_STORE_V2_DATA_SECTORS; ++index) {
        if (!v2_header_bit_get(index)) {
            continue;
        }

        uint8_t header[512];
        uint32_t size = 0U, sectors = 0U;
        infinos_object_id_t id;

        if (!v2_read_header(index, header, &size, &sectors, id)) {
            return -1;
        }

        if (memcmp(id, object_id, sizeof(id)) != 0) {
            continue;
        }

        if (offset > size || length > size - offset) {
            return -1;
        }

        uint8_t sector_buffer[512];
        size_t remaining = length;
        size_t position = offset;

        while (remaining != 0U) {
            uint32_t payload_sector =
                (uint32_t)(position / 512U);
            size_t sector_offset = position % 512U;
            size_t chunk = 512U - sector_offset;

            if (chunk > remaining) {
                chunk = remaining;
            }

            if (payload_sector >= sectors - 1U ||
                v2_read(v2_data_sector(index + 1U +
                         payload_sector), sector_buffer) != 0) {
                return -1;
            }

            memcpy(buffer, sector_buffer + sector_offset, chunk);
            buffer += chunk;
            position += chunk;
            remaining -= chunk;
        }

        return 0;
    }

    return -1;
}

static int v2_persist_object(
    const infinos_object_id_t object_id,
    const uint8_t *data,
    size_t size)
{
    if (v2_failed || object_id == NULL || data == NULL ||
        size == 0U ||
        size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE) {
        return -1;
    }

    uint32_t needed = 1U + (uint32_t)((size + 511U) / 512U);
    uint32_t first = 0U;

    for (uint32_t i = 0U;
         i < INFINOS_OBJECT_STORE_V2_DATA_SECTORS; ++i) {
        if (!v2_header_bit_get(i)) {
            continue;
        }

        uint8_t existing_header[512];
        uint32_t existing_size, existing_sectors;
        infinos_object_id_t existing_id;

        if (!v2_read_header(i, existing_header, &existing_size,
                            &existing_sectors, existing_id)) {
            return -1;
        }

        if (memcmp(existing_id, object_id, sizeof(existing_id)) == 0) {
            return existing_size == size ? 0 : -1;
        }
    }

    if (!v2_find_free_extent(needed, &first)) {
        return -2;
    }

    if (!v2_reserve_extent(first, needed)) {
        return -1;
    }

    uint8_t sector[512] = {0};

    if (v2_write(v2_data_sector(first), sector) != 0) {
        v2_release_extent(first, needed);
        return -1;
    }

    uint32_t payload_sectors = needed - 1U;
    size_t payload_bytes = (size_t)payload_sectors * 512U;

    memset(v2_payload_buffer, 0, payload_bytes);
    memcpy(v2_payload_buffer, data, size);

    if (v2_write_payload(
            v2_data_sector(first + 1U),
            payload_sectors,
            v2_payload_buffer) != 0) {
        v2_release_extent(first, needed);
        return -1;
    }

    uint8_t header[512];
    v2_write_header(header, first, (uint32_t)size,
                    needed, object_id);

    if (v2_write(v2_data_sector(first), header) != 0) {
        v2_release_extent(first, needed);
        return -1;
    }

    v2_header_bit_set(first, 1);

    if (!v2_commit_bitmap()) {
        v2_release_extent(first, needed);
        return -1;
    }

    return 0;
}

static int v2_remove_at(
    uint32_t index,
    const infinos_object_id_t object_id)
{
    if (v2_failed || object_id == NULL ||
        index >= INFINOS_OBJECT_STORE_V2_DATA_SECTORS ||
        !v2_header_bit_get(index)) {
        return -1;
    }

    uint8_t header[512];
    uint32_t size = 0U;
    uint32_t sectors = 0U;
    infinos_object_id_t stored_id;

    if (!v2_read_header(
            index, header, &size, &sectors, stored_id) ||
        memcmp(stored_id, object_id, sizeof(stored_id)) != 0) {
        return -1;
    }

    v2_header_bit_set(index, 0);

    for (uint32_t i = 0U; i < sectors; ++i)
        v2_bit_set(index + i, 0);

    if (!v2_commit_bitmap()) {
        v2_header_bit_set(index, 1);

        for (uint32_t i = 0U; i < sectors; ++i)
            v2_bit_set(index + i, 1);

        return -1;
    }

    memset(header, 0, sizeof(header));
    (void)v2_write(v2_data_sector(index), header);

    return 0;
}

static int v2_gc_begin(void)
{
    if (v2_failed || v2_gc_active)
        return -1;

    memcpy(v2_gc_previous_bitmap, v2_bitmap,
           sizeof(v2_gc_previous_bitmap));
    memcpy(v2_gc_previous_headers, v2_header_bitmap,
           sizeof(v2_gc_previous_headers));

    v2_gc_previous_generation = v2_generation;
    v2_gc_previous_active_copy = v2_active_copy;
    v2_gc_active = 1;

    return 0;
}

static int v2_gc_remove_at(
    uint32_t index,
    const infinos_object_id_t object_id)
{
    if (v2_failed || !v2_gc_active || object_id == NULL ||
        index >= INFINOS_OBJECT_STORE_V2_DATA_SECTORS ||
        !v2_header_bit_get(index)) {
        return -1;
    }

    uint8_t header[512];
    uint32_t size = 0U;
    uint32_t sectors = 0U;
    infinos_object_id_t stored_id;

    if (!v2_read_header(index, header, &size, &sectors, stored_id) ||
        memcmp(stored_id, object_id, sizeof(stored_id)) != 0) {
        return -1;
    }

    v2_header_bit_set(index, 0);

    for (uint32_t i = 0U; i < sectors; ++i)
        v2_bit_set(index + i, 0);

    return 0;
}

static int v2_gc_commit(void)
{
    if (!v2_gc_active)
        return -1;

    if (v2_failed) {
        v2_gc_active = 0;
        return -1;
    }

    int result = v2_commit_bitmap_from(
        v2_gc_previous_bitmap,
        v2_gc_previous_headers,
        v2_gc_previous_generation);

    if (!result) {
        memcpy(v2_bitmap, v2_gc_previous_bitmap,
               sizeof(v2_bitmap));
        memcpy(v2_header_bitmap, v2_gc_previous_headers,
               sizeof(v2_header_bitmap));

        v2_generation = v2_gc_previous_generation;
        v2_active_copy = v2_gc_previous_active_copy;
    }

    v2_gc_active = 0;
    return result ? 0 : -1;
}

static void v2_gc_abort(void)
{
    if (!v2_gc_active)
        return;

    memcpy(v2_bitmap, v2_gc_previous_bitmap,
           sizeof(v2_bitmap));
    memcpy(v2_header_bitmap, v2_gc_previous_headers,
           sizeof(v2_header_bitmap));

    v2_generation = v2_gc_previous_generation;
    v2_active_copy = v2_gc_previous_active_copy;
    v2_gc_active = 0;
}

static int v2_remove_object(
    const infinos_object_id_t object_id)
{
    if (v2_failed || object_id == NULL) {
        return -1;
    }

    for (uint32_t index = 0U;
         index < INFINOS_OBJECT_STORE_V2_DATA_SECTORS; ++index) {
        if (!v2_header_bit_get(index)) {
            continue;
        }

        uint8_t header[512];
        uint32_t size = 0U, sectors = 0U;
        infinos_object_id_t id;

        if (!v2_read_header(index, header, &size, &sectors, id)) {
            return -1;
        }

        if (memcmp(id, object_id, sizeof(id)) != 0) {
            continue;
        }

        return v2_remove_at(index, object_id);
    }

    return -1;
}

int infinos_object_store_disk_backend_v2_init_with_batch_io(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    infinos_object_store_sector_read_many_fn read_many,
    infinos_object_store_sector_write_many_fn write_many,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence)
{
    uint8_t sector[512];
    infinfs_disk_superblock_t superblock;

    if (read_sector == NULL || write_sector == NULL ||
        persistence == NULL ||
        start_sector != INFIN_DISK_OBJECT_STORE_START_SECTOR) {
        return -1;
    }

    v2_failed = 1;
    v2_gc_active = 0;
    v2_read = read_sector;
    v2_write = write_sector;
    v2_read_many = read_many;
    v2_write_many = write_many;
    v2_start = start_sector;

    if (v2_read(INFINFS_DISK_SUPERBLOCK_SECTOR, sector) != 0 ||
        !infinfs_disk_superblock_decode(sector, &superblock) ||
        !infinfs_disk_object_store_extension_v2_validate(sector)) {
        return -1;
    }

    if (start_sector + INFINOS_OBJECT_STORE_V2_REGION_SECTORS >
        INFINFS_DISK_TOTAL_SECTORS) {
        return -1;
    }

    memset(v2_bitmap, 0, sizeof(v2_bitmap));
    memset(v2_header_bitmap, 0, sizeof(v2_header_bitmap));
    v2_generation = 0U;
    v2_active_copy = 0U;

    if (!v2_recover_bitmap()) {
        return -1;
    }

    /* Bitmap recovery succeeded; validate through the normal scan path. */
    v2_failed = 0;

    for (uint32_t i = INFINOS_OBJECT_STORE_V2_DATA_SECTORS;
         i < V2_BITMAP_BYTES * 8U; ++i) {
        if (v2_bit_get(i) || v2_header_bit_get(i)) {
            v2_failed = 1;
            return -1;
        }
    }

    uint32_t sector_cursor = 0U;
    for (;;) {
        int result = v2_scan_next(&sector_cursor, NULL, NULL);
        if (result < 0) {
            v2_failed = 1;
            return -1;
        }
        if (result == 0) {
            break;
        }
    }

    persistence->persist = v2_persist_object;
    persistence->load = NULL;
    persistence->remove = v2_remove_object;
    persistence->scan = v2_scan_objects;
    persistence->scan_next = v2_scan_next;
    persistence->scan_next_extent = v2_scan_next_extent;
    persistence->remove_at = v2_remove_at;
    persistence->gc_begin = v2_gc_begin;
    persistence->gc_remove_at = v2_gc_remove_at;
    persistence->gc_commit = v2_gc_commit;
    persistence->gc_abort = v2_gc_abort;
    persistence->read = v2_read_object;
    persistence->verify = v2_verify_object;

    return 0;
}

int infinos_object_store_disk_backend_v2_init_with_batch(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    infinos_object_store_sector_write_many_fn write_many,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence)
{
    return infinos_object_store_disk_backend_v2_init_with_batch_io(
        read_sector, write_sector, NULL, write_many,
        start_sector, persistence);
}

int infinos_object_store_disk_backend_v2_init(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence)
{
    return infinos_object_store_disk_backend_v2_init_with_batch(
        read_sector, write_sector, NULL,
        start_sector, persistence);
}

int infinos_object_store_disk_backend_v2_initialize_empty(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    uint64_t start_sector)
{
    uint8_t sector[512];
    infinfs_disk_superblock_t superblock;

    if (read_sector == NULL || write_sector == NULL ||
        start_sector != INFIN_DISK_OBJECT_STORE_START_SECTOR) {
        return -1;
    }

    v2_read = read_sector;
    v2_write = write_sector;
    v2_read_many = NULL;
    v2_write_many = NULL;
    v2_start = start_sector;

    if (v2_read(INFINFS_DISK_SUPERBLOCK_SECTOR, sector) != 0 ||
        !infinfs_disk_superblock_decode(sector, &superblock) ||
        !infinfs_disk_object_store_extension_v2_validate(sector)) {
        return -1;
    }

    for (uint32_t i = 0U;
         i < INFINOS_OBJECT_STORE_V2_REGION_SECTORS; ++i) {
        if (v2_read(v2_start + i, sector) != 0) {
            return -1;
        }

        for (size_t j = 0U; j < sizeof(sector); ++j) {
            if (sector[j] != 0U) {
                return -1;
            }
        }
    }

    memset(v2_bitmap, 0, sizeof(v2_bitmap));
    memset(v2_header_bitmap, 0, sizeof(v2_header_bitmap));
    v2_generation = 0U;
    v2_active_copy = 1U;

    /* The region is verified empty; allow creation of its first bitmap. */
    v2_failed = 0;

    if (!v2_commit_bitmap() || !v2_commit_bitmap()) {
        v2_failed = 1;
        return -1;
    }

    v2_failed = 0;
    return 0;
}
