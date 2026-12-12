#include <stdio.h>
#include <string.h>

#include "disk_formatter.h"
#include "disk_mount.h"

#define TEST_DISK_SECTORS INFINFS_DISK_TOTAL_SECTORS

static uint8_t memory_disk[
    TEST_DISK_SECTORS * INFINFS_DISK_SECTOR_SIZE];

static int failed_write_sector = -1;
static int failed_read_sector = -1;
static uint32_t write_attempts;
static uint32_t batch_read_attempts;
static uint32_t largest_batch_read;
static uint32_t batch_write_attempts;

static int backend_read(
    void *context,
    uint32_t sector,
    uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    if (sector >= TEST_DISK_SECTORS ||
        (int)sector == failed_read_sector) {
        return 0;
    }

    memcpy(buffer,
           &disk[sector * INFINFS_DISK_SECTOR_SIZE],
           INFINFS_DISK_SECTOR_SIZE);

    return 1;
}

static int backend_write(
    void *context,
    uint32_t sector,
    const uint8_t buffer[INFINFS_DISK_SECTOR_SIZE])
{
    uint8_t *disk = context;

    write_attempts++;

    if (sector >= TEST_DISK_SECTORS ||
        (int)sector == failed_write_sector) {
        return 0;
    }

    memcpy(&disk[sector * INFINFS_DISK_SECTOR_SIZE],
           buffer,
           INFINFS_DISK_SECTOR_SIZE);

    return 1;
}

static int backend_write_many(
    void *context,
    uint32_t first_sector,
    uint32_t sector_count,
    const uint8_t *buffer)
{
    uint8_t *disk = context;

    batch_write_attempts++;

    if (buffer == NULL ||
        sector_count == 0U ||
        sector_count > INFINFS_DISK_MAX_READ_SECTORS ||
        first_sector >= TEST_DISK_SECTORS ||
        sector_count > TEST_DISK_SECTORS - first_sector) {
        return 0;
    }

    for (uint32_t i = 0U; i < sector_count; i++) {
        if ((int)(first_sector + i) == failed_write_sector) {
            return 0;
        }
    }

    memcpy(
        &disk[first_sector * INFINFS_DISK_SECTOR_SIZE],
        buffer,
        sector_count * INFINFS_DISK_SECTOR_SIZE);

    return 1;
}

static int backend_read_many(
    void *context,
    uint32_t first_sector,
    uint32_t sector_count,
    uint8_t *buffer)
{
    uint8_t *disk = context;

    batch_read_attempts++;

    if (sector_count == 0U ||
        sector_count > INFINFS_DISK_MAX_READ_SECTORS ||
        first_sector >= TEST_DISK_SECTORS ||
        sector_count > TEST_DISK_SECTORS - first_sector) {
        return 0;
    }

    if (sector_count > largest_batch_read) {
        largest_batch_read = sector_count;
    }

    for (uint32_t i = 0U; i < sector_count; i++) {
        if ((int)(first_sector + i) == failed_read_sector) {
            return 0;
        }
    }

    memcpy(buffer,
           &disk[first_sector * INFINFS_DISK_SECTOR_SIZE],
           sector_count * INFINFS_DISK_SECTOR_SIZE);

    return 1;
}

static int check(int condition, const char *name)
{
    printf("%s: %s\n", condition ? "PASS" : "FAIL", name);
    return condition;
}

static int sector_is_zero(uint32_t sector)
{
    const uint8_t *data =
        &memory_disk[sector * INFINFS_DISK_SECTOR_SIZE];

    for (uint32_t i = 0U; i < INFINFS_DISK_SECTOR_SIZE; i++) {
        if (data[i] != 0U) {
            return 0;
        }
    }

    return 1;
}

static int validate_metadata(void)
{
    infinfs_disk_node_t node;

    for (uint32_t i = 0U; i < INFINFS_DISK_NODE_COUNT; i++) {
        uint32_t sector =
            INFINFS_DISK_METADATA_START + i / 4U;

        uint32_t offset =
            (i % 4U) * INFINFS_DISK_NODE_SIZE;

        const uint8_t *record =
            &memory_disk[
                sector * INFINFS_DISK_SECTOR_SIZE + offset];

        if (!infinfs_disk_node_decode(record, &node)) {
            return 0;
        }

        if (i == 0U) {
            if (node.state != INFINFS_DISK_NODE_USED ||
                node.type != INFINFS_DISK_NODE_DIRECTORY ||
                node.parent != 0U ||
                strcmp(node.name, "/") != 0) {
                return 0;
            }
        } else if (node.state != INFINFS_DISK_NODE_FREE) {
            return 0;
        }
    }

    return 1;
}

int main(void)
{
    int failures = 0;

    infinfs_disk_io_t disk = {
        .context = memory_disk,
        .read = backend_read,
        .write = backend_write,
        .read_many = backend_read_many,
        .write_many = backend_write_many
    };

    memset(memory_disk, 0, sizeof(memory_disk));
    failed_write_sector = -1;
    failed_read_sector = -1;
    write_attempts = 0U;
    batch_read_attempts = 0U;
    largest_batch_read = 0U;
    batch_write_attempts = 0U;

    failures += !check(
        infinfs_disk_probe(&disk) ==
            INFINFS_DISK_PROBE_BLANK_CANDIDATE,
        "probe identifies a zero superblock as a blank candidate");

    failures += !check(
        batch_read_attempts == 0U,
        "blank-candidate probe does not scan the entire disk");

    failed_read_sector = 9;
    write_attempts = 0U;

    failures += !check(
        !infinfs_disk_format_volume(&disk),
        "formatter rejects a disk when a batch read fails");

    failures += !check(
        write_attempts == 0U,
        "failed full-disk verification performs no writes");

    failed_read_sector = -1;

    failures += !check(
        infinfs_disk_format_volume(&disk),
        "format zeroed disk");

    failures += !check(
        batch_write_attempts == 2U,
        "formatter uses exactly two batch writes");

    failures += !check(
        write_attempts == 1U,
        "formatter commits with one final single-sector write");

    failures += !check(
        validate_metadata(),
        "validate root and all free metadata records");

    failures += !check(
        infinfs_disk_superblock_decode(memory_disk, &(infinfs_disk_superblock_t){0}),
        "validate committed superblock");

    int bitmap_valid = 1;

    for (uint32_t sector = INFINFS_DISK_DATA_START;
         sector < INFINFS_DISK_DATA_START +
                  INFINFS_DISK_DATA_SECTORS;
         sector++) {

        uint32_t bit = sector - INFINFS_DISK_DATA_START;
        uint32_t byte_offset = bit / 8U;
        uint32_t bitmap_sector =
            INFINFS_DISK_BITMAP_START +
            byte_offset / INFINFS_DISK_SECTOR_SIZE;
        uint32_t bitmap_offset =
            byte_offset % INFINFS_DISK_SECTOR_SIZE;

        uint8_t value = memory_disk[
            bitmap_sector * INFINFS_DISK_SECTOR_SIZE +
            bitmap_offset];

        int allocated =
            (value & (uint8_t)(1U << (bit % 8U))) != 0U;

        int expected =
            sector >= INFIN_DISK_OBJECT_STORE_START_SECTOR &&
            sector < INFIN_DISK_OBJECT_STORE_END_SECTOR;

        if (allocated != expected) {
            bitmap_valid = 0;
            break;
        }
    }

    failures += !check(
        bitmap_valid,
        "bitmap reserves object-store sectors only");

    failures += !check(
        infinfs_disk_mount(&disk) == INFINFS_OK,
        "mount freshly formatted filesystem");

    failures += !check(
        infinfs_disk_probe(&disk) == INFINFS_DISK_PROBE_FORMATTED,
        "probe identifies healthy formatted volume");

    /*
     * A valid V2 Object Store extension must also probe as formatted.
     * Preserve and restore the in-memory superblock around this check.
     */
    uint8_t saved_superblock[INFINFS_DISK_SECTOR_SIZE];
    memcpy(saved_superblock, memory_disk, sizeof(saved_superblock));

    failures += !check(
        infinfs_disk_object_store_extension_v2_encode(memory_disk),
        "encode V2 Object Store extension");

    failures += !check(
        infinfs_disk_object_store_extension_v2_validate(memory_disk),
        "validate V2 Object Store extension");

    failures += !check(
        infinfs_disk_probe(&disk) == INFINFS_DISK_PROBE_FORMATTED,
        "probe accepts healthy V2 formatted volume");

    memcpy(memory_disk, saved_superblock, sizeof(saved_superblock));

    uint32_t corrupt_offset =
        INFINFS_DISK_METADATA_START * INFINFS_DISK_SECTOR_SIZE + 8U;
    uint8_t saved_byte = memory_disk[corrupt_offset];
    memory_disk[corrupt_offset] ^= 0x5AU;

    failures += !check(
        infinfs_disk_probe(&disk) == INFINFS_DISK_PROBE_CORRUPT,
        "probe rejects corrupted filesystem metadata");

    memory_disk[corrupt_offset] = saved_byte;

    failed_read_sector = (int)INFINFS_DISK_METADATA_START;
    failures += !check(
        infinfs_disk_probe(&disk) == INFINFS_DISK_PROBE_IO_ERROR,
        "probe reports metadata read failure");
    failed_read_sector = -1;

    /*
     * A second format must refuse to overwrite the filesystem.
     */
    uint32_t previous_attempts = write_attempts;

    failures += !check(
        !infinfs_disk_format_volume(&disk),
        "refuse to format nonzero reserved region");

    failures += !check(
        write_attempts == previous_attempts,
        "refusal performs no writes");

    memset(memory_disk, 0, sizeof(memory_disk));
    memory_disk[
        INFIN_DISK_OBJECT_STORE_START_SECTOR *
        INFINFS_DISK_SECTOR_SIZE] = 0xA5U;
    write_attempts = 0U;

    failures += !check(
        !infinfs_disk_format_volume(&disk),
        "refuse format when object-store region is nonzero");

    failures += !check(
        write_attempts == 0U,
        "reserved-region refusal performs no writes");

    /*
     * Nonzero data outside filesystem metadata must never
     * be mistaken for a blank disk or overwritten.
     */
    memset(memory_disk, 0, sizeof(memory_disk));
    memory_disk[
        (INFINFS_DISK_DATA_START + 10U) *
        INFINFS_DISK_SECTOR_SIZE] = 0xA5U;
    write_attempts = 0U;

    failures += !check(
        infinfs_disk_probe(&disk) ==
            INFINFS_DISK_PROBE_BLANK_CANDIDATE,
        "probe identifies zero-superblock disk as a candidate");

    failures += !check(
        !infinfs_disk_format_volume(&disk),
        "refuse to format disk with existing data-region contents");

    failures += !check(
        write_attempts == 0U,
        "data-region refusal performs no writes");

    /*
     * Simulate an interrupted format. The superblock must
     * remain zero when a metadata write fails.
     */
    memset(memory_disk, 0, sizeof(memory_disk));
    memset(memory_disk, 0, sizeof(memory_disk));
    failed_write_sector = 2;
    write_attempts = 0U;
    batch_write_attempts = 0U;

    failures += !check(
        !infinfs_disk_format_volume(&disk),
        "report metadata write failure");

    failures += !check(
        sector_is_zero(INFINFS_DISK_SUPERBLOCK_SECTOR),
        "failed format leaves superblock uncommitted");

    failures += !check(
        batch_write_attempts == 1U,
        "metadata batch failure stops subsequent writes");

    failures += !check(
        write_attempts == 0U,
        "metadata batch failure prevents superblock commit");

    failed_write_sector = -1;

    /*
     * Exercise the incremental destructive-recovery wipe.
     * The staging buffer must support the formatter's largest
     * verification read, not merely one wipe batch.
     */
    static uint8_t wipe_staging[
        INFINFS_DISK_MAX_READ_SECTORS * INFINFS_DISK_SECTOR_SIZE];

    infinfs_disk_io_t wipe_disk = disk;
    wipe_disk.batch_buffer = wipe_staging;

    infinfs_disk_wipe_context_t wipe = {0};

    memset(memory_disk, 0xA5, sizeof(memory_disk));
    batch_write_attempts = 0U;

    failures += !check(
        infinfs_disk_wipe_begin(&wipe, &wipe_disk),
        "incremental wipe begins with valid disk");

    failures += !check(
        batch_write_attempts == 0U,
        "wipe begin performs no disk writes");

    failures += !check(
        !infinfs_disk_wipe_finish(&wipe),
        "wipe finish rejects incomplete wipe");

    failures += !check(
        infinfs_disk_wipe_step(&wipe, 1U) ==
            INFINFS_DISK_WIPE_MORE,
        "first incremental wipe step reports more work");

    failures += !check(
        batch_write_attempts == 1U &&
        wipe.next_sector == INFINFS_DISK_WIPE_STEP_SECTORS,
        "one wipe step writes exactly one bounded batch");

    failures += !check(
        memory_disk[0] == 0U &&
        memory_disk[
            INFINFS_DISK_WIPE_STEP_SECTORS *
            INFINFS_DISK_SECTOR_SIZE] == 0xA5U,
        "wipe step clears only its assigned sector range");

    infinfs_disk_wipe_result_t wipe_result =
        INFINFS_DISK_WIPE_MORE;

    while (wipe_result == INFINFS_DISK_WIPE_MORE) {
        wipe_result = infinfs_disk_wipe_step(&wipe, 1U);
    }

    failures += !check(
        wipe_result == INFINFS_DISK_WIPE_COMPLETE &&
        wipe.next_sector == INFINFS_DISK_TOTAL_SECTORS,
        "incremental wipe reaches the final sector");

    failures += !check(
        infinfs_disk_wipe_finish(&wipe),
        "completed incremental wipe formats the volume");

    failures += !check(
        infinfs_disk_mount(&wipe_disk) == INFINFS_OK,
        "mount volume after incremental wipe and format");

    memset(memory_disk, 0xA5, sizeof(memory_disk));
    failed_write_sector = 100;

    failures += !check(
        infinfs_disk_wipe_begin(&wipe, &wipe_disk),
        "begin wipe before simulated write failure");

    failures += !check(
        infinfs_disk_wipe_step(&wipe, 1U) ==
            INFINFS_DISK_WIPE_ERROR,
        "incremental wipe reports batch write failure");

    failures += !check(
        !wipe.active,
        "failed incremental wipe becomes inactive");

    failed_write_sector = -1;

    printf("%s: disk formatter tests\n",
           failures == 0 ? "PASS" : "FAIL");

    return failures == 0 ? 0 : 1;
}
