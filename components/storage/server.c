#include <microkit.h>
#include <stdint.h>

#include "virtio_blk.h"
#include "storage_protocol.h"

#define STORAGE_STAGING \
    ((uint8_t *)(uintptr_t)INFINOS_STORAGE_STAGING_ADDRESS)

#define OBJECT_STORE_STORAGE_STAGING \
    ((uint8_t *)(uintptr_t)INFINOS_STORAGE_OBJECT_STORE_STAGING_ADDRESS)

/*
 * Storage starts read-only. Only InfinFS may authorize disk writes.
 */
static uint32_t storage_write_mode =
    INFINOS_STORAGE_WRITE_MODE_READ_ONLY;

static microkit_msginfo respond(uint32_t status, uint32_t value)
{
    microkit_mr_set(0, status);
    microkit_mr_set(1, value);
    return microkit_msginfo_new(0, INFINOS_STORAGE_RESPONSE_WORDS);
}

void init(void)
{
    microkit_dbg_puts(
        "INFINOS|STORAGE: service starting\n");

    storage_write_mode = INFINOS_STORAGE_WRITE_MODE_READ_ONLY;

    virtio_blk_probe();
}

microkit_msginfo protected(microkit_channel ch, microkit_msginfo msginfo)
{
    uint32_t request_words = microkit_msginfo_get_count(msginfo);

    if ((ch != INFINOS_STORAGE_ENDPOINT &&
         ch != INFINOS_STORAGE_OBJECT_STORE_ENDPOINT) ||
        microkit_msginfo_get_label(msginfo) != INFINOS_STORAGE_MSG ||
        request_words < INFINOS_STORAGE_REQUEST_WORDS) {
        return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
    }

    uint32_t version = (uint32_t)microkit_mr_get(0);
    uint32_t operation = (uint32_t)microkit_mr_get(1);
    uint64_t sector = (uint64_t)microkit_mr_get(2);

    if (version != INFINOS_STORAGE_PROTOCOL_VERSION) {
        return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
    }

    /*
     * Write authorization is controlled exclusively by InfinFS.
     * Object Store cannot change the Storage write policy.
     */
    if (operation == INFINOS_STORAGE_OP_SET_WRITE_MODE) {
        uint32_t requested_mode = (uint32_t)microkit_mr_get(2);

        if (ch != INFINOS_STORAGE_ENDPOINT ||
            request_words != INFINOS_STORAGE_REQUEST_WORDS ||
            requested_mode > INFINOS_STORAGE_WRITE_MODE_NORMAL) {
            return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
        }

        storage_write_mode = requested_mode;

        microkit_dbg_puts(
            "INFINOS|STORAGE: write authorization mode changed\n");

        return respond(
            INFINOS_STORAGE_STATUS_OK,
            storage_write_mode);
    }

    if (operation == INFINOS_STORAGE_OP_GET_INFO) {
        microkit_dbg_puts("INFINOS|STORAGE: handling GET_INFO\n");
        if (ch != INFINOS_STORAGE_ENDPOINT ||
            request_words != INFINOS_STORAGE_REQUEST_WORDS) {
            return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
        }

        uint64_t capacity = virtio_blk_capacity();
        microkit_dbg_puts("INFINOS|STORAGE: GET_INFO response ready\n");
        microkit_mr_set(0, INFINOS_STORAGE_STATUS_OK);
        microkit_mr_set(1, (uint32_t)capacity);
        microkit_mr_set(2, (uint32_t)(capacity >> 32));
        microkit_mr_set(3, virtio_blk_ready() ? 1U : 0U);
        return microkit_msginfo_new(
            0, INFINOS_STORAGE_INFO_RESPONSE_WORDS);
    }

    if (operation == INFINOS_STORAGE_OP_READ_SECTORS) {
        if ((ch != INFINOS_STORAGE_ENDPOINT &&
             ch != INFINOS_STORAGE_OBJECT_STORE_ENDPOINT) ||
            request_words != INFINOS_STORAGE_READ_MANY_REQUEST_WORDS) {
            return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
        }

        uint32_t count = (uint32_t)microkit_mr_get(3);
        uint32_t max_count =
            ch == INFINOS_STORAGE_OBJECT_STORE_ENDPOINT
                ? INFINOS_STORAGE_OBJECT_STORE_STAGING_SIZE /
                    INFINOS_STORAGE_SECTOR_SIZE
                : INFINOS_STORAGE_MAX_READ_SECTORS;

        if (count == 0U || count > max_count) {
            return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
        }

        uint8_t *staging =
            ch == INFINOS_STORAGE_OBJECT_STORE_ENDPOINT
                ? OBJECT_STORE_STORAGE_STAGING
                : STORAGE_STAGING;

        if (virtio_blk_read_sectors(sector, count, staging) != 0) {
            return respond(INFINOS_STORAGE_STATUS_IO, 0U);
        }

        return respond(
            INFINOS_STORAGE_STATUS_OK,
            count * INFINOS_STORAGE_SECTOR_SIZE);
    }

    if (operation == INFINOS_STORAGE_OP_WRITE_SECTORS) {
        if ((ch != INFINOS_STORAGE_ENDPOINT &&
             ch != INFINOS_STORAGE_OBJECT_STORE_ENDPOINT) ||
            request_words != INFINOS_STORAGE_READ_MANY_REQUEST_WORDS) {
            return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
        }

        uint32_t count = (uint32_t)microkit_mr_get(3);
        uint32_t max_count =
            ch == INFINOS_STORAGE_OBJECT_STORE_ENDPOINT
                ? INFINOS_STORAGE_OBJECT_STORE_STAGING_SIZE /
                    INFINOS_STORAGE_SECTOR_SIZE
                : INFINOS_STORAGE_MAX_WRITE_SECTORS;

        if (storage_write_mode ==
                INFINOS_STORAGE_WRITE_MODE_READ_ONLY ||
            (ch == INFINOS_STORAGE_OBJECT_STORE_ENDPOINT &&
             storage_write_mode !=
                INFINOS_STORAGE_WRITE_MODE_NORMAL) ||
            count == 0U || count > max_count) {
            return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
        }

        uint8_t *staging =
            ch == INFINOS_STORAGE_OBJECT_STORE_ENDPOINT
                ? OBJECT_STORE_STORAGE_STAGING
                : STORAGE_STAGING;

        if (virtio_blk_write_sectors(
                sector, count, staging) != 0) {
            return respond(INFINOS_STORAGE_STATUS_IO, 0U);
        }

        return respond(
            INFINOS_STORAGE_STATUS_OK,
            count * INFINOS_STORAGE_SECTOR_SIZE);
    }

    if (request_words != INFINOS_STORAGE_REQUEST_WORDS) {
        return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
    }

    uint8_t *staging =
        ch == INFINOS_STORAGE_OBJECT_STORE_ENDPOINT
            ? OBJECT_STORE_STORAGE_STAGING
            : STORAGE_STAGING;

    if (operation == INFINOS_STORAGE_OP_READ_SECTOR) {
        if (virtio_blk_read_sector(sector, staging) != 0) {
            return respond(INFINOS_STORAGE_STATUS_IO, 0U);
        }
    } else if (operation == INFINOS_STORAGE_OP_WRITE_SECTOR) {
        if (storage_write_mode ==
                INFINOS_STORAGE_WRITE_MODE_READ_ONLY ||
            (ch == INFINOS_STORAGE_OBJECT_STORE_ENDPOINT &&
             storage_write_mode !=
                INFINOS_STORAGE_WRITE_MODE_NORMAL)) {
            return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
        }

        if (virtio_blk_write_sector(sector, staging) != 0) {
            return respond(INFINOS_STORAGE_STATUS_IO, 0U);
        }
    } else {
        return respond(INFINOS_STORAGE_STATUS_INVALID, 0U);
    }

    return respond(
        INFINOS_STORAGE_STATUS_OK,
        INFINOS_STORAGE_SECTOR_SIZE);
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts(
        "INFINOS|STORAGE: unexpected notification\n");
}
