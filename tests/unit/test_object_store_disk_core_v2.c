#define INFINOS_V2_BACKEND_HELPERS_ONLY
#include "test_object_store_disk_backend_v2.c"
#undef INFINOS_V2_BACKEND_HELPERS_ONLY

int main(void)
{
    infinos_object_store_persistence_t persistence;
    infinfs_disk_superblock_t sb;
    infinos_object_id_t ids[3];
    const infinos_object_id_t *live_ids;
    uint8_t payloads[3][73];
    uint8_t recovered[73];
    uint32_t verify_ms = 0U;
    uint32_t scan_remove_ms = 0U;
    int failures = 0;

    memset(disk, 0, sizeof(disk));
    memset(superblock, 0, sizeof(superblock));
    writes_before_failure = -1;
    writes_until_one_shot_failure = -1;
    successful_write_count = 0U;

    infinfs_disk_superblock_init(&sb);

    failures += !check(
        infinfs_disk_superblock_encode(&sb, superblock) &&
        infinfs_disk_object_store_extension_v2_encode(superblock),
        "prepare production-core V2 superblock");

    failures += !check(
        infinos_object_store_disk_backend_v2_initialize_empty(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR) == 0,
        "initialize production-core V2 region");

    failures += !check(
        infinos_object_store_disk_backend_init(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) == 0,
        "initialize production-core V2 backend");

    for (unsigned i = 0U; i < 3U; ++i) {
        for (unsigned j = 0U; j < sizeof(payloads[i]); ++j)
            payloads[i][j] = (uint8_t)(i * 71U + j);

        infinos_sha256(payloads[i], sizeof(payloads[i]), ids[i]);

        if (persistence.persist(
                ids[i], payloads[i], sizeof(payloads[i])) != 0) {
            failures += !check(0, "persist production-core test objects");
            goto done;
        }
    }

    failures += !check(1, "persist three production-core test objects");

    failures += !check(
        infinos_object_store_init_persistent(&persistence) ==
            INFINOS_OBJECT_OK,
        "initialize actual production disk core");

    live_ids = (const infinos_object_id_t *)ids;

    /*
     * First attempt: fail the first bitmap-sector write.
     * The production core must abort the collection and preserve all data.
     */
    successful_write_count = 0U;
    writes_before_failure = 0;

    infinos_object_status_t failed_status =
        infinos_object_store_collect(
            live_ids, 1U, &verify_ms, &scan_remove_ms);

    writes_before_failure = -1;

    failures += !check(
        failed_status == INFINOS_OBJECT_IO_ERROR,
        "production GC reports failed transaction");

    failures += !check(
        infinos_object_store_disk_backend_init(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) == 0 &&
        persistence.read(ids[0], 0U, recovered, sizeof(recovered)) == 0 &&
        persistence.read(ids[1], 0U, recovered, sizeof(recovered)) == 0 &&
        persistence.read(ids[2], 0U, recovered, sizeof(recovered)) == 0,
        "recover all objects after failed production GC");

    /*
     * Retry: retain object zero and remove objects one and two.
     * One transaction should write exactly three bitmap sectors.
     */
    failures += !check(
        infinos_object_store_init_persistent(&persistence) ==
            INFINOS_OBJECT_OK,
        "reinitialize production core after recovery");

    successful_write_count = 0U;

    infinos_object_status_t success_status =
        infinos_object_store_collect(
            live_ids, 1U, &verify_ms, &scan_remove_ms);

    failures += !check(
        success_status == INFINOS_OBJECT_OK,
        "production GC commits successfully");

    failures += !check(
        successful_write_count ==
            INFINOS_OBJECT_STORE_V2_BITMAP_SECTORS,
        "multiple removals use exactly one three-sector bitmap commit");

    failures += !check(
        infinos_object_store_disk_backend_init(
            read_sector, write_sector,
            INFIN_DISK_OBJECT_STORE_START_SECTOR,
            &persistence) == 0 &&
        persistence.read(ids[0], 0U, recovered, sizeof(recovered)) == 0 &&
        persistence.read(ids[1], 0U, recovered, sizeof(recovered)) != 0 &&
        persistence.read(ids[2], 0U, recovered, sizeof(recovered)) != 0,
        "recover only live object after production GC");

done:
    printf("Production-core V2 failures: %d\n", failures);
    return failures == 0 ? 0 : 1;
}
