#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "disk_backend_v2.h"
#include "disk_backend.h"
#include "disk_format.h"
#include "object_store.h"

#define SECTORS INFINOS_OBJECT_STORE_V2_REGION_SECTORS
#define COPY_BYTES (INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS * 512U)
#define BITMAP_OFFSET 32U
#define BITMAP_BYTES ((INFINOS_OBJECT_STORE_V2_DATA_SECTORS + 7U) / 8U)
#define CRC_OFFSET 24U

#ifndef INFINOS_V2_BACKEND_HELPERS_ONLY
static uint32_t test_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^
                ((crc & 1U) ? 0xEDB88320U : 0U);
        }
    }
    return ~crc;
}

#endif

static uint8_t disk[SECTORS][512];
static uint8_t superblock[512];
static int writes_before_failure = -1;
static int writes_until_one_shot_failure = -1;
static unsigned successful_write_count;
static int arm_read_failure_after_writes = 0;
static int fail_next_read = 0;

static int check(int ok, const char *name)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    return ok;
}

static int read_sector(uint64_t sector, uint8_t buffer[512])
{
    if (fail_next_read) {
        fail_next_read = 0;
        return -1;
    }

    if (sector == INFINFS_DISK_SUPERBLOCK_SECTOR) {
        memcpy(buffer, superblock, 512);
        return 0;
    }

    if (sector < INFIN_DISK_OBJECT_STORE_START_SECTOR ||
        sector >= INFIN_DISK_OBJECT_STORE_END_SECTOR) {
        return -1;
    }

    memcpy(buffer, disk[sector - INFIN_DISK_OBJECT_STORE_START_SECTOR],
           512);
    return 0;
}

static int write_sector(uint64_t sector, const uint8_t buffer[512])
{
    if (sector < INFIN_DISK_OBJECT_STORE_START_SECTOR ||
        sector >= INFIN_DISK_OBJECT_STORE_END_SECTOR) {
        return -1;
    }

    if (writes_until_one_shot_failure == 0) {
        writes_until_one_shot_failure = -1;
        return -1;
    }
    if (writes_until_one_shot_failure > 0) {
        --writes_until_one_shot_failure;
    }

    if (writes_before_failure == 0) {
        return -1;
    }
    if (writes_before_failure > 0) {
        --writes_before_failure;

        if (arm_read_failure_after_writes &&
            writes_before_failure == 0) {
            arm_read_failure_after_writes = 0;
            fail_next_read = 1;
        }
    }

    memcpy(disk[sector - INFIN_DISK_OBJECT_STORE_START_SECTOR],
           buffer, 512);
    ++successful_write_count;
    return 0;
}

#ifndef INFINOS_V2_BACKEND_HELPERS_ONLY
static void make_id(infinos_object_id_t id, unsigned value)
{
    for (unsigned i = 0; i < sizeof(infinos_object_id_t); ++i) {
        id[i] = (uint8_t)(value + i);
    }
}

#endif

#ifndef INFINOS_V2_BACKEND_HELPERS_ONLY
int main(void)
{
    infinos_object_store_persistence_t persistence;
    infinfs_disk_superblock_t sb;
    infinos_object_id_t ids[40];
    uint8_t payload[73], recovered[73];
    int failures = 0;

    memset(disk, 0, sizeof(disk));
    infinfs_disk_superblock_init(&sb);

    failures += !check(
        infinfs_disk_superblock_encode(&sb, superblock) &&
        infinfs_disk_object_store_extension_v2_encode(superblock),
        "prepare V2 superblock");

    failures += !check(
        infinos_object_store_disk_backend_v2_initialize_empty(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR) == 0,
        "initialize empty V2 region");

    failures += !check(
        infinos_object_store_disk_backend_init(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) == 0,
        "initialize V2 backend");

    for (unsigned i = 0; i < 40; ++i) {
        make_id(ids[i], i + 1U);

        for (unsigned j = 0; j < sizeof(payload); ++j) {
            payload[j] = (uint8_t)(i + j);
        }

        if (persistence.persist(ids[i], payload, sizeof(payload)) != 0) {
            failures += !check(0, "persist 40 objects");
            goto done;
        }
    }

    failures += !check(1, "persist more than 32 objects");

    failures += !check(
        infinos_object_store_disk_backend_init(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) == 0,
        "recover V2 backend after restart");

    for (unsigned i = 0; i < 40; ++i) {
        infinos_object_id_t found;
        size_t size = 0;

        if (persistence.scan(i, found, &size) != 1 ||
            memcmp(found, ids[i], sizeof(found)) != 0 ||
            size != sizeof(payload)) {
            failures += !check(0, "enumerate recovered objects");
            goto done;
        }
    }

    failures += !check(1, "enumerate all 40 recovered objects");



    for (unsigned j = 0; j < sizeof(payload); ++j) {
        payload[j] = (uint8_t)(7U + j);
    }

    failures += !check(
        persistence.read(ids[7], 9U, recovered, 19U) == 0 &&
        memcmp(recovered, payload + 9U, 19U) == 0,
        "read bounded object range");

    failures += !check(
        persistence.remove(ids[7]) == 0,
        "remove object");

    make_id(ids[7], 99U);
    failures += !check(
        persistence.persist(ids[7], payload, sizeof(payload)) == 0,
        "reuse released extent");

    writes_before_failure = 0;
    int remove_result = persistence.remove(ids[7]);
    writes_before_failure = -1;

    failures += !check(
        remove_result != 0,
        "reject deletion when bitmap commit fails");

    failures += !check(
        infinos_object_store_disk_backend_init(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) == 0 &&
        persistence.read(ids[7], 0U, recovered, 1U) == 0,
        "recover object after interrupted deletion commit");

    writes_before_failure = 3;
    remove_result = persistence.remove(ids[7]);
    writes_before_failure = -1;

    failures += !check(
        remove_result == 0,
        "commit deletion despite header cleanup failure");

    failures += !check(
        infinos_object_store_disk_backend_init(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) == 0 &&
        persistence.read(ids[7], 0U, recovered, 1U) != 0,
        "keep deleted object hidden after header cleanup failure");

    failures += !check(
        persistence.persist(ids[7], payload, sizeof(payload)) == 0,
        "reuse extent after interrupted header cleanup");

    arm_read_failure_after_writes = 1;
    writes_before_failure = 3;
    remove_result = persistence.remove(ids[7]);
    writes_before_failure = -1;
    arm_read_failure_after_writes = 0;

    failures += !check(
        remove_result == 0,
        "confirm bitmap commit after transient readback failure");

    failures += !check(
        infinos_object_store_disk_backend_init(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) == 0 &&
        persistence.read(ids[7], 0U, recovered, 1U) != 0,
        "confirm deletion after readback failure");

    failures += !check(
        persistence.persist(ids[7], payload, sizeof(payload)) == 0,
        "reuse extent after readback failure");

    failures += !check(
        persistence.scan(39U, NULL, NULL) == 1 &&
        persistence.scan(40U, NULL, NULL) == 0,
        "enumerate after deletion and reuse");

    {
        infinos_object_id_t interrupted_id;
        infinos_object_id_t recovered_id;

        make_id(interrupted_id, 120U);
        writes_before_failure = 6;
        int interrupted = persistence.persist(
            interrupted_id, payload, sizeof(payload));
        writes_before_failure = -1;

        failures += !check(
            interrupted != 0,
            "interrupt object publication");

        failures += !check(
            infinos_object_store_disk_backend_init(
                read_sector, write_sector,
                INFIN_DISK_OBJECT_STORE_START_SECTOR,
                &persistence) == 0,
            "recover after interrupted publication");

        failures += !check(
            persistence.scan(40U, NULL, NULL) == 0,
            "hide interrupted object after recovery");

        {
            infinos_object_id_t transient_id;
            make_id(transient_id, 122U);

            arm_read_failure_after_writes = 1;
            writes_before_failure = 9;
            int publish_result = persistence.persist(
                transient_id, payload, sizeof(payload));
            writes_before_failure = -1;
            arm_read_failure_after_writes = 0;

            failures += !check(
                publish_result == 0,
                "confirm publication after transient readback failure");

            failures += !check(
                infinos_object_store_disk_backend_init(
                    read_sector, write_sector,
                    INFIN_DISK_OBJECT_STORE_START_SECTOR,
                    &persistence) == 0 &&
                persistence.read(
                    transient_id, 0U, recovered, 1U) == 0,
                "recover published object after readback failure");
        }

        {
            uint8_t saved[COPY_BYTES];
            uint8_t *first = &disk[0][0];
            uint8_t *copy = &disk[
                INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS
            ][0];

            memcpy(saved, copy, sizeof(saved));
            memcpy(copy, first, sizeof(saved));
            copy[BITMAP_OFFSET] ^= 1U;
            memset(copy + CRC_OFFSET, 0, 4U);

            uint32_t crc = test_crc32(copy, COPY_BYTES);
            copy[CRC_OFFSET] = (uint8_t)crc;
            copy[CRC_OFFSET + 1U] = (uint8_t)(crc >> 8);
            copy[CRC_OFFSET + 2U] = (uint8_t)(crc >> 16);
            copy[CRC_OFFSET + 3U] = (uint8_t)(crc >> 24);

            failures += !check(
                infinos_object_store_disk_backend_init(
                    read_sector, write_sector,
                    INFIN_DISK_OBJECT_STORE_START_SECTOR,
                    &persistence) != 0,
                "reject equal-generation conflicting maps");

            memcpy(copy, saved, sizeof(saved));

            failures += !check(
                infinos_object_store_disk_backend_init(
                    read_sector, write_sector,
                    INFIN_DISK_OBJECT_STORE_START_SECTOR,
                    &persistence) == 0,
                "recover after restoring bitmap copy");
        }

        make_id(recovered_id, 121U);
        failures += !check(
            persistence.persist(
                recovered_id, payload, sizeof(payload)) == 0,
            "persist after interrupted publication");

        {
            static const char *stages[] = {
                "initial header",
                "payload",
                "final header",
                "publication bitmap"
            };

            for (unsigned stage = 0U; stage < 4U; ++stage) {
                infinos_object_id_t failed_id;
                char message[96];

                make_id(failed_id, 130U + stage);

                writes_until_one_shot_failure = 3 + (int)stage;
                int result = persistence.persist(
                    failed_id, payload, sizeof(payload));
                writes_until_one_shot_failure = -1;

                snprintf(message, sizeof(message),
                         "reject failure at %s", stages[stage]);
                failures += !check(result != 0, message);

                snprintf(message, sizeof(message),
                         "recover after %s failure", stages[stage]);
                failures += !check(
                    infinos_object_store_disk_backend_init(
                        read_sector, write_sector,
                        INFIN_DISK_OBJECT_STORE_START_SECTOR,
                        &persistence) == 0,
                    message);

                snprintf(message, sizeof(message),
                         "hide object after %s failure", stages[stage]);
                failures += !check(
                    persistence.read(failed_id, 0U, recovered, 1U) != 0,
                    message);

                snprintf(message, sizeof(message),
                         "reuse extent after %s failure", stages[stage]);
                failures += !check(
                    persistence.persist(
                        failed_id, payload, sizeof(payload)) == 0,
                    message);

                failures += !check(
                    persistence.remove(failed_id) == 0,
                    "remove object after extent reuse");
            }
        }
    }

    /*
     * Exercise the public object-store API with more than 32 objects.
     * Start with a clean V2 region to isolate this integration phase.
     */
    {
        infinos_object_id_t api_ids[40];
        uint8_t api_payloads[40][73];
        const uint8_t *loaded = NULL;
        size_t loaded_size = 0U;
        uint8_t range[19];
        size_t reported_size = 0U;

        memset(disk, 0, sizeof(disk));

        failures += !check(
            infinos_object_store_disk_backend_v2_initialize_empty(
                read_sector, write_sector,
                INFIN_DISK_OBJECT_STORE_START_SECTOR) == 0 &&
            infinos_object_store_disk_backend_init(
                read_sector, write_sector,
                INFIN_DISK_OBJECT_STORE_START_SECTOR,
                &persistence) == 0 &&
            infinos_object_store_init_persistent(&persistence) ==
                INFINOS_OBJECT_OK,
            "initialize public persistent object store");

        for (unsigned i = 0U; i < 40U; ++i) {
            for (unsigned j = 0U; j < sizeof(api_payloads[i]); ++j)
                api_payloads[i][j] = (uint8_t)(i * 3U + j);

            if (infinos_object_store_put(
                    api_payloads[i], sizeof(api_payloads[i]),
                    api_ids[i]) != INFINOS_OBJECT_OK) {
                failures += !check(0, "public API stores 40 objects");
                goto integration_done;
            }
        }

        failures += !check(
            infinos_object_store_count() == 40U,
            "public API counts more than 32 objects");

        failures += !check(
            infinos_object_store_bytes_used() == 40U * 73U,
            "public API accounts for persistent bytes");

        failures += !check(
            infinos_object_store_verify(api_ids[39]) ==
                INFINOS_OBJECT_OK,
            "verify object beyond 32-slot boundary");

        failures += !check(
            infinos_object_store_read(
                api_ids[39], 11U, range, sizeof(range),
                &reported_size) == INFINOS_OBJECT_OK &&
            reported_size == sizeof(api_payloads[39]) &&
            memcmp(range, api_payloads[39] + 11U, sizeof(range)) == 0,
            "read object beyond 32-slot boundary");

        failures += !check(
            infinos_object_store_get(
                api_ids[39], &loaded, &loaded_size) ==
                INFINOS_OBJECT_OK &&
            loaded_size == sizeof(api_payloads[39]) &&
            memcmp(loaded, api_payloads[39], loaded_size) == 0,
            "get object beyond 32-slot boundary");

        failures += !check(
            infinos_object_store_init_persistent(&persistence) ==
                INFINOS_OBJECT_OK &&
            infinos_object_store_count() == 40U,
            "recover 40 objects through public API");

        failures += !check(
            infinos_object_store_verify(api_ids[39]) ==
                INFINOS_OBJECT_OK,
            "verify recovered object beyond 32");

        failures += !check(
            infinos_object_store_remove(api_ids[0]) ==
                INFINOS_OBJECT_OK &&
            infinos_object_store_count() == 39U,
            "remove persistent object through public API");

        uint32_t collect_verify_ms = 0U;
        uint32_t collect_scan_remove_ms = 0U;

        failures += !check(
            infinos_object_store_collect(
                &api_ids[1], 19U,
                &collect_verify_ms, &collect_scan_remove_ms) ==
                INFINOS_OBJECT_OK &&
            infinos_object_store_count() == 19U,
            "collect persistent objects beyond 32");

        failures += !check(
            infinos_object_store_bytes_used() == 19U * 73U,
            "account bytes after persistent collection");

        failures += !check(
            infinos_object_store_init_persistent(&persistence) ==
                INFINOS_OBJECT_OK &&
            infinos_object_store_count() == 19U &&
            infinos_object_store_verify(api_ids[19]) ==
                INFINOS_OBJECT_OK,
            "recover after persistent collection");

integration_done:
        ;
    }


    /*
     * Verify transactional GC staging, rollback, and durable commit.
     */
    {
        infinos_object_id_t gc_ids[2];
        uint8_t gc_payload[73];

        for (unsigned i = 0U; i < sizeof(gc_payload); ++i)
            gc_payload[i] = (uint8_t)(0xC0U + i);

        make_id(gc_ids[0], 210U);
        make_id(gc_ids[1], 211U);

        failures += !check(
            persistence.persist(gc_ids[0], gc_payload,
                                sizeof(gc_payload)) == 0 &&
            persistence.persist(gc_ids[1], gc_payload,
                                sizeof(gc_payload)) == 0,
            "persist transactional GC objects");

        failures += !check(
            persistence.gc_begin != NULL &&
            persistence.gc_remove_at != NULL &&
            persistence.gc_commit != NULL &&
            persistence.gc_abort != NULL &&
            persistence.scan_next_extent != NULL,
            "expose transactional GC callbacks");

        if (persistence.gc_begin != NULL &&
            persistence.gc_remove_at != NULL &&
            persistence.gc_commit != NULL &&
            persistence.gc_abort != NULL &&
            persistence.scan_next_extent != NULL) {
            uint32_t cursor = 0U;
            uint32_t extent0 = UINT32_MAX;
            uint32_t extent1 = UINT32_MAX;
            size_t object_size = 0U;
            infinos_object_id_t found_id;

            int found0 = 0;
            int found1 = 0;

            uint32_t current_extent = UINT32_MAX;

            while (persistence.scan_next_extent(
                       &cursor, &current_extent, found_id,
                       &object_size) == 1) {
                if (memcmp(found_id, gc_ids[0],
                           sizeof(found_id)) == 0) {
                    extent0 = current_extent;
                    found0 = 1;
                } else if (memcmp(found_id, gc_ids[1],
                                  sizeof(found_id)) == 0) {
                    extent1 = current_extent;
                    found1 = 1;
                }

                if (found0 && found1)
                    break;
            }

            failures += !check(
                found0 && found1 && extent0 != UINT32_MAX &&
                extent1 != UINT32_MAX,
                "locate transactional GC extents");

            if (found0 && found1) {
                failures += !check(
                    persistence.gc_begin() == 0 &&
                    persistence.gc_remove_at(extent0, gc_ids[0]) == 0 &&
                    persistence.gc_remove_at(extent1, gc_ids[1]) == 0,
                    "stage multiple GC removals");

                writes_before_failure = 0;
                int failed_commit = persistence.gc_commit();
                writes_before_failure = -1;

                failures += !check(
                    failed_commit != 0,
                    "reject failed transactional bitmap commit");

                failures += !check(
                    infinos_object_store_disk_backend_init(
                        read_sector, write_sector,
                        INFIN_DISK_OBJECT_STORE_START_SECTOR,
                        &persistence) == 0 &&
                    persistence.read(gc_ids[0], 0U, recovered, 1U) == 0 &&
                    persistence.read(gc_ids[1], 0U, recovered, 1U) == 0,
                    "recover both objects after failed GC commit");

                failures += !check(
                    persistence.gc_begin() == 0 &&
                    persistence.gc_remove_at(extent0, gc_ids[0]) == 0 &&
                    persistence.gc_remove_at(extent1, gc_ids[1]) == 0 &&
                    persistence.gc_commit() == 0,
                    "commit batched GC removals");

                failures += !check(
                    infinos_object_store_disk_backend_init(
                        read_sector, write_sector,
                        INFIN_DISK_OBJECT_STORE_START_SECTOR,
                        &persistence) == 0 &&
                    persistence.read(gc_ids[0], 0U, recovered, 1U) != 0 &&
                    persistence.read(gc_ids[1], 0U, recovered, 1U) != 0,
                    "recover committed GC deletions");
            }
        }
    }

    /*
     * Verify that payload corruption is detected and restoration succeeds.
     */
    {
        infinos_object_id_t valid_id;
        uint8_t valid_payload[73];
        uint32_t extent = UINT32_MAX;
        size_t disk_index = 0U;
        int found = 0;

        for (unsigned i = 0U; i < sizeof(valid_payload); ++i)
            valid_payload[i] = (uint8_t)(0xA5U ^ i);

        infinos_sha256(valid_payload, sizeof(valid_payload), valid_id);

        failures += !check(
            persistence.persist(valid_id, valid_payload,
                                sizeof(valid_payload)) == 0,
            "persist content-addressed corruption-test object");

        failures += !check(
            persistence.verify(valid_id) == INFINOS_OBJECT_OK,
            "verify intact V2 payload");

        for (uint32_t i = 0U;
             i < INFINOS_OBJECT_STORE_V2_DATA_SECTORS; ++i) {
            uint64_t header_sector =
                INFIN_DISK_OBJECT_STORE_START_SECTOR +
                INFINOS_OBJECT_STORE_V2_METADATA_SECTORS + i;

            const uint8_t *header =
                disk[header_sector -
                     INFIN_DISK_OBJECT_STORE_START_SECTOR];

            if (header[0] == 0x58U &&
                header[1] == 0x42U &&
                header[2] == 0x4FU &&
                header[3] == 0x49U &&
                memcmp(header + 20U, valid_id,
                       sizeof(valid_id)) == 0) {
                extent = i;
                found = 1;
                break;
            }
        }

        failures += !check(found, "locate content-addressed V2 object");

        if (found) {
            uint64_t payload_sector =
                INFIN_DISK_OBJECT_STORE_START_SECTOR +
                INFINOS_OBJECT_STORE_V2_METADATA_SECTORS +
                extent + 1U;

            disk_index = (size_t)(
                payload_sector -
                INFIN_DISK_OBJECT_STORE_START_SECTOR);

            disk[disk_index][0] ^= 0x01U;

            failures += !check(
                persistence.verify(valid_id) ==
                    INFINOS_OBJECT_INTEGRITY_ERROR,
                "detect corrupted V2 object payload");

            disk[disk_index][0] ^= 0x01U;

            failures += !check(
                persistence.verify(valid_id) == INFINOS_OBJECT_OK,
                "verify V2 object after payload restoration");
        }
    }

done:
    printf("V2 failures: %d\n", failures);
    return failures != 0;
}
#endif
