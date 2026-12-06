#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "disk_backend.h"
#include "disk_format.h"

#define FAKE_SECTOR_COUNT \
    (INFINOS_OBJECT_STORE_DISK_SLOT_COUNT * \
     INFINOS_OBJECT_STORE_DISK_SECTORS_PER_SLOT)

static uint8_t fake_disk[FAKE_SECTOR_COUNT][512];
static uint8_t fake_superblock[INFINFS_DISK_SECTOR_SIZE];
static int writes_before_failure = -1;
static int fail_read_sector = -1;

static uint8_t payload[INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE];
static uint8_t recovered[INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE];

static int check(int condition, const char *name)
{
    if (!condition) {
        printf("FAIL: %s\n", name);
        return 0;
    }

    printf("PASS: %s\n", name);
    return 1;
}

static int fake_read(uint64_t sector, uint8_t buffer[512])
{
    if (sector == INFINFS_DISK_SUPERBLOCK_SECTOR) {
        memcpy(buffer, fake_superblock, 512);
        return 0;
    }

    if (sector < INFIN_DISK_OBJECT_STORE_START_SECTOR ||
        sector >= INFIN_DISK_OBJECT_STORE_END_SECTOR) {
        return -1;
    }

    const uint64_t relative_sector =
        sector - INFIN_DISK_OBJECT_STORE_START_SECTOR;

    if (relative_sector == (uint64_t)fail_read_sector) {
        return -1;
    }

    memcpy(buffer, fake_disk[relative_sector], 512);
    return 0;
}

static int fake_write(uint64_t sector, const uint8_t buffer[512])
{
    if (sector < INFIN_DISK_OBJECT_STORE_START_SECTOR ||
        sector >= INFIN_DISK_OBJECT_STORE_END_SECTOR) {
        return -1;
    }

    if (writes_before_failure == 0) {
        return -1;
    }

    if (writes_before_failure > 0) {
        --writes_before_failure;
    }

    memcpy(fake_disk[
               sector - INFIN_DISK_OBJECT_STORE_START_SECTOR],
           buffer, 512);
    return 0;
}

static void make_id(infinos_object_id_t id, uint8_t value)
{
    for (size_t i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
        id[i] = (uint8_t)(value + i);
    }
}

static void format_fake_superblock(void)
{
    infinfs_disk_superblock_t superblock;
    infinfs_disk_superblock_init(&superblock);
    (void)infinfs_disk_superblock_encode(
        &superblock, fake_superblock);
    (void)infinfs_disk_object_store_extension_encode(
        fake_superblock);
}

static int setup(infinos_object_store_persistence_t *persistence)
{
    format_fake_superblock();
    return infinos_object_store_disk_backend_init(
        fake_read,
        fake_write,
        INFIN_DISK_OBJECT_STORE_START_SECTOR,
        persistence);
}

int main(void)
{
    int passed = 1;
    infinos_object_store_persistence_t persistence;
    infinos_object_id_t id;
    infinos_object_id_t loaded_id;
    size_t loaded_size = 0U;

    memset(fake_disk, 0, sizeof(fake_disk));
    format_fake_superblock();
    writes_before_failure = -1;
    fail_read_sector = -1;

    for (size_t i = 0; i < sizeof(payload); ++i) {
        payload[i] = (uint8_t)((i * 37U + 11U) & 0xFFU);
    }

    passed &= check(
        setup(&persistence) == 0,
        "backend initialization");

    passed &= check(
        infinos_object_store_disk_backend_init(
            NULL, fake_write, 0U, &persistence) != 0,
        "reject missing read callback");

    passed &= check(
        infinos_object_store_disk_backend_init(
            fake_read, NULL, 0U, &persistence) != 0,
        "reject missing write callback");

    passed &= check(
        infinos_object_store_disk_backend_init(
            fake_read, fake_write, 0U, NULL) != 0,
        "reject missing persistence output");

    passed &= check(
        infinos_object_store_disk_backend_init(
            fake_read,
            fake_write,
            INFIN_DISK_OBJECT_STORE_START_SECTOR + 1U,
            &persistence) != 0,
        "reject incorrect object store start sector");

    memset(fake_superblock, 0, sizeof(fake_superblock));

    passed &= check(
        infinos_object_store_disk_backend_init(
            fake_read,
            fake_write,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) != 0,
        "reject unformatted disk");

    format_fake_superblock();
    fake_superblock[56] ^= 0x01U;

    passed &= check(
        infinos_object_store_disk_backend_init(
            fake_read,
            fake_write,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) != 0,
        "reject corrupted object store reservation marker");

    format_fake_superblock();
    fake_superblock[68] ^= 0x01U;

    passed &= check(
        infinos_object_store_disk_backend_init(
            fake_read,
            fake_write,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) != 0,
        "reject corrupted object store extension CRC");

    format_fake_superblock();

    passed &= check(
        setup(&persistence) == 0,
        "initialize backend after rejected disk fixtures");


    /* Basic persistence and recovery after backend reinitialization. */
    make_id(id, 0x21U);

    passed &= check(
        persistence.persist(id, payload, 777U) == 0,
        "persist ordinary object");

    passed &= check(
        setup(&persistence) == 0,
        "reinitialize backend");

    memset(recovered, 0, sizeof(recovered));
    memset(loaded_id, 0, sizeof(loaded_id));

    passed &= check(
        persistence.load(0U, loaded_id, recovered,
                         sizeof(recovered), &loaded_size) == 1,
        "recover persisted object");

    passed &= check(
        loaded_size == 777U &&
        memcmp(loaded_id, id, sizeof(id)) == 0 &&
        memcmp(recovered, payload, loaded_size) == 0,
        "recovered ID, size and bytes match");

    /* Existing IDs are idempotent, but conflicting bytes are rejected. */
    passed &= check(
        persistence.persist(id, payload, 777U) == 0,
        "same object publication is idempotent");

    payload[0] ^= 0xFFU;

    passed &= check(
        persistence.persist(id, payload, 777U) != 0,
        "reject conflicting bytes for existing ID");

    payload[0] ^= 0xFFU;

    /* Empty objects still have a durable metadata record. */
    memset(fake_disk, 0, sizeof(fake_disk));
    make_id(id, 0x42U);

    passed &= check(
        persistence.persist(id, NULL, 0U) == 0,
        "persist empty object");

    loaded_size = 123U;
    memset(loaded_id, 0, sizeof(loaded_id));

    passed &= check(
        persistence.load(0U, loaded_id, recovered,
                         sizeof(recovered), &loaded_size) == 1 &&
        loaded_size == 0U &&
        memcmp(loaded_id, id, sizeof(id)) == 0,
        "recover empty object");

    /* Maximum-size objects occupy all 128 payload sectors. */
    memset(fake_disk, 0, sizeof(fake_disk));
    make_id(id, 0x63U);

    passed &= check(
        persistence.persist(id, payload,
                           INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE) == 0,
        "persist maximum-size object");

    memset(recovered, 0, sizeof(recovered));
    loaded_size = 0U;

    passed &= check(
        persistence.load(0U, loaded_id, recovered,
                         sizeof(recovered), &loaded_size) == 1 &&
        loaded_size == sizeof(payload) &&
        memcmp(recovered, payload, sizeof(payload)) == 0,
        "recover maximum-size object");

    /* Invalid arguments must not publish anything. */
    memset(fake_disk, 0, sizeof(fake_disk));

    passed &= check(
        persistence.persist(id, NULL, 1U) != 0,
        "reject NULL data for nonempty object");

    passed &= check(
        persistence.persist(id, payload,
                            INFINOS_OBJECT_STORE_MAX_OBJECT_SIZE + 1U) != 0,
        "reject oversized object");

    passed &= check(
        persistence.load(INFINOS_OBJECT_STORE_DISK_SLOT_COUNT,
                         loaded_id, recovered, sizeof(recovered),
                         &loaded_size) != 0,
        "reject out-of-range slot");

    /* A failed payload write must leave the metadata slot empty. */
    memset(fake_disk, 0, sizeof(fake_disk));
    make_id(id, 0x74U);
    writes_before_failure = 0;

    passed &= check(
        persistence.persist(id, payload, 700U) != 0,
        "payload write failure reported");

    writes_before_failure = -1;
    loaded_size = 99U;

    passed &= check(
        persistence.load(0U, loaded_id, recovered,
                         sizeof(recovered), &loaded_size) == 0 &&
        loaded_size == 0U,
        "failed payload write leaves slot unpublished");

    passed &= check(
        persistence.persist(id, payload, 700U) == 0,
        "retry after payload write failure");

    /* A failed metadata commit must also leave the slot unpublished. */
    memset(fake_disk, 0, sizeof(fake_disk));
    writes_before_failure = 1;

    passed &= check(
        persistence.persist(id, payload, 100U) != 0,
        "metadata commit failure reported");

    writes_before_failure = -1;
    loaded_size = 99U;

    passed &= check(
        persistence.load(0U, loaded_id, recovered,
                         sizeof(recovered), &loaded_size) == 0 &&
        loaded_size == 0U,
        "failed metadata commit leaves slot unpublished");

    passed &= check(
        persistence.persist(id, payload, 100U) == 0,
        "retry after metadata commit failure");

    /* A corrupt, nonempty header must not be mistaken for a free slot. */
    memset(fake_disk, 0, sizeof(fake_disk));
    make_id(id, 0x85U);

    passed &= check(
        persistence.persist(id, payload, 100U) == 0,
        "prepare metadata corruption test");

    fake_disk[0][0] ^= 0x80U;

    passed &= check(
        persistence.load(0U, loaded_id, recovered,
                         sizeof(recovered), &loaded_size) != 0,
        "reject corrupted metadata header");

    make_id(loaded_id, 0x96U);

    passed &= check(
        persistence.persist(loaded_id, payload, 100U) != 0,
        "do not reuse corrupted nonempty slot");

    /* A read failure is reported, not interpreted as an empty slot. */
    fail_read_sector = 0;

    passed &= check(
        persistence.load(0U, loaded_id, recovered,
                         sizeof(recovered), &loaded_size) != 0,
        "report sector read failure");

    fail_read_sector = -1;

    /* Fill all slots and verify that the seventeenth object is rejected. */
    memset(fake_disk, 0, sizeof(fake_disk));

    int all_slots_written = 1;

    for (uint8_t i = 0; i < INFINOS_OBJECT_STORE_DISK_SLOT_COUNT; ++i) {
        make_id(id, (uint8_t)(i + 1U));

        if (persistence.persist(id, payload, 1U) != 0) {
            all_slots_written = 0;
            break;
        }
    }

    passed &= check(
        all_slots_written,
        "persist objects into all sixteen slots");

    make_id(id, 0xF1U);

    passed &= check(
        persistence.persist(id, payload, 1U) != 0,
        "reject seventeenth object when full");

    printf("\n%s: object store disk backend tests\n",
           passed ? "PASS" : "FAIL");

    return passed ? 0 : 1;
}
