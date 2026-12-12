#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "disk_backend.h"
#include "disk_format.h"
#include "disk_backend_v2.h"

#define DISK_MAGIC 0x494F424AU
#define DISK_VERSION 1U
#define DISK_CRC_OFFSET 508U

static infinos_object_store_sector_read_fn disk_read;
static infinos_object_store_sector_write_fn disk_write;
static uint64_t disk_start;
static size_t disk_slot_count;

static uint32_t crc32(const uint8_t *data, size_t size)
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

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static uint64_t slot_sector(size_t slot)
{
    return disk_start +
           (uint64_t)slot * INFINOS_OBJECT_STORE_DISK_SECTORS_PER_SLOT;
}

static int all_zero(const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        if (data[i] != 0U) {
            return 0;
        }
    }

    return 1;
}

static int valid_header(const uint8_t header[512],
                        uint32_t *size_out,
                        uint32_t *sectors_out)
{
    uint32_t size = get_u32(header + 8);
    uint32_t sectors = get_u32(header + 12);

    if (get_u32(header) != DISK_MAGIC ||
        get_u32(header + 4) != DISK_VERSION ||
        size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE ||
        sectors != (size + 511U) / 512U ||
        sectors > INFINOS_OBJECT_STORE_DISK_DATA_SECTORS ||
        get_u32(header + DISK_CRC_OFFSET) !=
            crc32(header, DISK_CRC_OFFSET)) {
        return 0;
    }

    /* Reserved bytes must be canonical zeroes. */
    if (!all_zero(header + 48, DISK_CRC_OFFSET - 48U)) {
        return 0;
    }

    *size_out = size;
    *sectors_out = sectors;
    return 1;
}

static int read_header(size_t slot, uint8_t header[512])
{
    return disk_read(slot_sector(slot), header);
}

static int load_slot(size_t slot,
                     infinos_object_id_t object_id,
                     uint8_t *data,
                     size_t capacity,
                     size_t *size)
{
    uint8_t header[512];

    if (slot >= disk_slot_count ||
        object_id == NULL || data == NULL || size == NULL ||
        disk_read == NULL ||
        read_header(slot, header) != 0) {
        return -1;
    }

    if (all_zero(header, sizeof(header))) {
        *size = 0U;
        return 0;
    }

    uint32_t object_size;
    uint32_t sectors;

    if (!valid_header(header, &object_size, &sectors) ||
        object_size > capacity) {
        return -1;
    }

    for (uint32_t i = 0; i < sectors; ++i) {
        uint8_t sector[512];

        if (disk_read(slot_sector(slot) + 1U + i, sector) != 0) {
            return -1;
        }

        size_t offset = (size_t)i * 512U;
        size_t remaining = object_size - offset;
        size_t amount = remaining < 512U ? remaining : 512U;

        for (size_t j = 0; j < amount; ++j) {
            data[offset + j] = sector[j];
        }
    }

    for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
        object_id[i] = header[16U + i];
    }

    *size = object_size;
    return 1;
}


static int scan_objects(size_t index,
                        infinos_object_id_t object_id,
                        size_t *size)
{
    size_t found = 0U;
    uint8_t header[512];

    if (object_id == NULL || size == NULL)
        return -1;

    for (size_t slot = 0;
         slot < disk_slot_count; ++slot) {
        uint32_t object_size, sectors;

        if (read_header(slot, header) != 0)
            return -1;

        if (all_zero(header, sizeof(header)))
            continue;

        if (!valid_header(header, &object_size, &sectors))
            return -1;

        if (found++ != index)
            continue;

        for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i)
            object_id[i] = header[16U + i];

        *size = object_size;
        return 1;
    }

    return 0;
}

static infinos_object_status_t disk_verify_object(
    const infinos_object_id_t object_id)
{
    if (object_id == NULL)
        return INFINOS_OBJECT_INVALID;
    if (disk_read == NULL)
        return INFINOS_OBJECT_IO_ERROR;

    uint8_t header[512];
    uint8_t sector[512];
    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];

    for (size_t slot = 0U;
         slot < disk_slot_count; ++slot) {
        uint32_t object_size, sectors;

        if (read_header(slot, header) != 0)
            return INFINOS_OBJECT_IO_ERROR;

        if (all_zero(header, sizeof(header)))
            continue;

        if (!valid_header(header, &object_size, &sectors))
            return INFINOS_OBJECT_INTEGRITY_ERROR;

        if (memcmp(header + 16U, object_id,
                   INFINOS_SHA256_DIGEST_SIZE) != 0)
            continue;

        infinos_sha256_context_t hash;
        infinos_sha256_init(&hash);

        size_t remaining = object_size;

        for (uint32_t i = 0U; i < sectors; ++i) {
            if (disk_read(slot_sector(slot) + 1U + i, sector) != 0)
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

static int read_object(const infinos_object_id_t object_id,
                       size_t offset,
                       uint8_t *buffer,
                       size_t length)
{
    uint8_t header[512];
    uint32_t object_size, sectors;

    if (object_id == NULL || (length != 0U && buffer == NULL))
        return -1;

    for (size_t slot = 0;
         slot < disk_slot_count; ++slot) {
        if (read_header(slot, header) != 0)
            return -1;

        if (all_zero(header, sizeof(header)))
            continue;

        if (!valid_header(header, &object_size, &sectors))
            return -1;

        size_t i;
        for (i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
            if (header[16U + i] != object_id[i])
                break;
        }
        if (i != INFINOS_SHA256_DIGEST_SIZE)
            continue;

        if (offset > object_size || length > object_size - offset)
            return -1;

        while (length != 0U) {
            size_t sector_index = offset / 512U;
            size_t sector_offset = offset % 512U;
            size_t amount = 512U - sector_offset;
            uint8_t sector[512];

            if (amount > length)
                amount = length;

            if (sector_index >= sectors ||
                disk_read(slot_sector(slot) + 1U + sector_index,
                          sector) != 0)
                return -1;

            for (size_t j = 0; j < amount; ++j)
                buffer[j] = sector[sector_offset + j];

            buffer += amount;
            offset += amount;
            length -= amount;
        }
        return 0;
    }

    return -1;
}

static int persist_object(const infinos_object_id_t object_id,
                          const uint8_t *data,
                          size_t size)
{
    uint8_t header[512];
    size_t free_slot = disk_slot_count;

    if (disk_read == NULL || disk_write == NULL ||
        object_id == NULL ||
        (data == NULL && size != 0U) ||
        size > INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE) {
        return -1;
    }

    /*
     * Find an unused slot. Any malformed nonempty slot makes the
     * scan fail closed rather than risking overwriting recoverable data.
     */
    for (size_t slot = 0;
         slot < disk_slot_count;
         ++slot) {
        if (read_header(slot, header) != 0) {
            return -11;
        }

        if (all_zero(header, sizeof(header))) {
            if (free_slot == disk_slot_count) {
                free_slot = slot;
            }
            continue;
        }

        uint32_t existing_size;
        uint32_t existing_sectors;

        if (!valid_header(header, &existing_size, &existing_sectors)) {
            return -12;
        }

        int same_id = 1;

        for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
            if (header[16U + i] != object_id[i]) {
                same_id = 0;
                break;
            }
        }

        if (same_id) {
            /* An existing ID is idempotent only for identical content. */
            if (existing_size != size) {
                return -1;
            }

            for (uint32_t i = 0; i < existing_sectors; ++i) {
                uint8_t sector[512];

                if (disk_read(slot_sector(slot) + 1U + i,
                              sector) != 0) {
                    return -1;
                }

                size_t offset = (size_t)i * 512U;
                size_t remaining = size - offset;
                size_t amount = remaining < 512U ? remaining : 512U;

                for (size_t j = 0; j < amount; ++j) {
                    if (sector[j] != data[offset + j]) {
                        return -1;
                    }
                }
            }

            return 0;
        }
    }

    if (free_slot == disk_slot_count) {
        return -1;
    }

    uint32_t sectors = (uint32_t)((size + 511U) / 512U);

    /* Write and zero-pad payload sectors before publishing metadata. */
    for (uint32_t i = 0; i < sectors; ++i) {
        uint8_t sector[512];
        for (size_t j = 0; j < 512U; ++j) {
            sector[j] = 0;
        }

        size_t offset = (size_t)i * 512U;
        size_t remaining = size - offset;
        size_t amount = remaining < 512U ? remaining : 512U;

        for (size_t j = 0; j < amount; ++j) {
            sector[j] = data[offset + j];
        }

        if (disk_write(slot_sector(free_slot) + 1U + i,
                       sector) != 0) {
            return -13;
        }
    }

    /* Construct the commit record only after all payload writes succeed. */
    for (size_t i = 0; i < sizeof(header); ++i) {
        header[i] = 0U;
    }

    put_u32(header, DISK_MAGIC);
    put_u32(header + 4, DISK_VERSION);
    put_u32(header + 8, (uint32_t)size);
    put_u32(header + 12, sectors);

    for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
        header[16U + i] = object_id[i];
    }

    put_u32(header + DISK_CRC_OFFSET,
            crc32(header, DISK_CRC_OFFSET));

    if (disk_write(slot_sector(free_slot), header) != 0) {
        return -14;
    }
    return 0;
}

static int remove_object(
    const infinos_object_id_t object_id)
{
    uint8_t header[512];

    if (disk_read == NULL || disk_write == NULL ||
        object_id == NULL) {
        return -1;
    }

    for (size_t slot = 0;
         slot < disk_slot_count;
         ++slot) {
        if (read_header(slot, header) != 0) {
            return -1;
        }

        if (all_zero(header, sizeof(header))) {
            continue;
        }

        uint32_t size;
        uint32_t sectors;

        if (!valid_header(header, &size, &sectors)) {
            return -1;
        }

        int match = 1;
        for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
            if (header[16U + i] != object_id[i]) {
                match = 0;
                break;
            }
        }

        if (!match) {
            continue;
        }

        /* Invalidate the commit header; payload is now unreachable. */
        for (size_t i = 0; i < sizeof(header); ++i) {
            header[i] = 0U;
        }

        return disk_write(slot_sector(slot), header) == 0 ? 0 : -1;
    }

    /* Already absent is safe and makes removal idempotent. */
    return 0;
}

int infinos_object_store_disk_backend_init_with_batch_io(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    infinos_object_store_sector_read_many_fn read_many,
    infinos_object_store_sector_write_many_fn write_many,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence)
{
    uint8_t superblock_sector[INFINFS_DISK_SECTOR_SIZE];
    infinfs_disk_superblock_t superblock;

    if (read_sector == NULL ||
        write_sector == NULL ||
        persistence == NULL) {
        return -1;
    }

    if (start_sector != INFIN_DISK_OBJECT_STORE_START_SECTOR) {
        return -1;
    }

    if (read_sector(
            INFINFS_DISK_SUPERBLOCK_SECTOR,
            superblock_sector) != 0) {
        return -1;
    }

    if (!infinfs_disk_superblock_decode(
            superblock_sector, &superblock)) {
        return -1;
    }

    if (infinfs_disk_object_store_extension_v2_validate(
            superblock_sector)) {
        return infinos_object_store_disk_backend_v2_init_with_batch_io(
            read_sector, write_sector, read_many, write_many,
            start_sector, persistence);
    }

    if (!infinfs_disk_object_store_extension_validate(
            superblock_sector)) {
        return -1;
    }

    size_t slot_count = get_u32(superblock_sector + 60U);

    const uint64_t span =
        (uint64_t)slot_count *
        INFINOS_OBJECT_STORE_DISK_SECTORS_PER_SLOT;

    if (slot_count == 0U ||
        start_sector > UINT64_MAX - (span - 1U) ||
        start_sector + span > INFINFS_DISK_TOTAL_SECTORS) {
        return -1;
    }

    disk_slot_count = slot_count;
    disk_read = read_sector;
    disk_write = write_sector;
    disk_start = start_sector;

    persistence->persist = persist_object;
    persistence->load = load_slot;
    persistence->remove = remove_object;
    persistence->scan = scan_objects;
    persistence->scan_next = NULL;
    persistence->scan_next_extent = NULL;
    persistence->remove_at = NULL;
    persistence->gc_begin = NULL;
    persistence->gc_remove_at = NULL;
    persistence->gc_commit = NULL;
    persistence->gc_abort = NULL;
    persistence->read = read_object;
    persistence->verify = disk_verify_object;

    return 0;
}

int infinos_object_store_disk_backend_init_with_batch(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    infinos_object_store_sector_write_many_fn write_many,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence)
{
    return infinos_object_store_disk_backend_init_with_batch_io(
        read_sector, write_sector, NULL, write_many,
        start_sector, persistence);
}

int infinos_object_store_disk_backend_init(
    infinos_object_store_sector_read_fn read_sector,
    infinos_object_store_sector_write_fn write_sector,
    uint64_t start_sector,
    infinos_object_store_persistence_t *persistence)
{
    return infinos_object_store_disk_backend_init_with_batch(
        read_sector, write_sector, NULL,
        start_sector, persistence);
}
