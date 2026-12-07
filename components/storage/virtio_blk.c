#include <microkit.h>
#include <stdint.h>
#include <stddef.h>

#include "virtio_blk.h"

#define VIRTIO_BLK_OFFSET       0xC00U

#define VIRTIO_MAGIC            0x000U
#define VIRTIO_VERSION          0x004U
#define VIRTIO_DEVICE_ID        0x008U
#define VIRTIO_DEVICE_FEATURES  0x010U
#define VIRTIO_DEVICE_FEATURES_SEL 0x014U
#define VIRTIO_DRIVER_FEATURES  0x020U
#define VIRTIO_DRIVER_FEATURES_SEL 0x024U
#define VIRTIO_GUEST_PAGE_SIZE  0x028U
#define VIRTIO_QUEUE_SEL        0x030U
#define VIRTIO_QUEUE_NUM_MAX    0x034U
#define VIRTIO_QUEUE_NUM        0x038U
#define VIRTIO_QUEUE_ALIGN      0x03CU
#define VIRTIO_QUEUE_PFN        0x040U
#define VIRTIO_QUEUE_NOTIFY     0x050U
#define VIRTIO_STATUS           0x070U

#define VIRTIO_CONFIG           0x100U
#define VIRTIO_BLK_CAPACITY_LOW  0x00U
#define VIRTIO_BLK_CAPACITY_HIGH 0x04U

#define VIRTIO_EXPECTED_MAGIC   0x74726976U
#define VIRTIO_EXPECTED_VERSION 1U
#define VIRTIO_DEVICE_BLOCK     2U

#define VIRTIO_SECTOR_SIZE      512U
#define VIRTIO_PAGE_SIZE        4096U
#define VIRTIO_QUEUE_SIZE       128U
#define VIRTIO_DMA_SIZE         0x1000000U

#define VIRTIO_STATUS_ACKNOWLEDGE 1U
#define VIRTIO_STATUS_DRIVER      2U
#define VIRTIO_STATUS_DRIVER_OK   4U
#define VIRTIO_STATUS_FAILED      128U

uintptr_t storage_mmio_vaddr;
uintptr_t virtio_blk_queue_vaddr;
uintptr_t virtio_blk_queue_paddr;

static uint32_t configured_queue_size;
static uint64_t capacity_sectors;
/* Allow efficient word stores without strict-aliasing violations. */
typedef uint64_t virtio_copy_word_t
    __attribute__((__may_alias__));

static int device_ready;

static uint64_t infinfs_perf_ticks(void)
{
    uint64_t ticks;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(ticks));
    return ticks;
}

static uint32_t infinfs_perf_ms(uint64_t ticks)
{
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    return frequency == 0U
        ? 0U
        : (uint32_t)((ticks * 1000U) / frequency);
}

static uint64_t perf_wait_ticks;
static uint64_t perf_dma_copy_ticks;
static uint64_t perf_read_bytes;
static int perf_reported;


#define VIRTIO_DESC_NEXT  1U
#define VIRTIO_DESC_WRITE 2U
#define VIRTIO_BLK_T_IN   0U
#define VIRTIO_BLK_T_OUT  1U

#define VIRTIO_REQUEST_HEADER_OFFSET 0x10000U
#define VIRTIO_REQUEST_DATA_OFFSET   0x10100U
#define VIRTIO_MAX_READ_SECTORS      16384U
#define VIRTIO_REQUEST_STATUS_OFFSET 0x810200U

#define VIRTIO_READ_TIMEOUT 10000000U

typedef struct {
    uint64_t address;
    uint32_t length;
    uint16_t flags;
    uint16_t next;
} virtio_desc_t;

typedef struct {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
} virtio_blk_request_t;

typedef struct {
    uint16_t flags;
    uint16_t index;
    uint16_t ring[VIRTIO_QUEUE_SIZE];
} virtio_avail_t;

typedef struct {
    uint32_t id;
    uint32_t length;
} virtio_used_elem_t;

typedef struct {
    uint16_t flags;
    uint16_t index;
    virtio_used_elem_t ring[VIRTIO_QUEUE_SIZE];
} virtio_used_t;

_Static_assert(sizeof(virtio_desc_t) == 16,
               "VirtIO descriptor must be 16 bytes");
_Static_assert(sizeof(virtio_blk_request_t) == 16,
               "VirtIO block header must be 16 bytes");


static volatile uint32_t *blk_reg(uint32_t offset)
{
    return (volatile uint32_t *)(
        storage_mmio_vaddr + VIRTIO_BLK_OFFSET + offset);
}

static void blk_barrier(void)
{
    __asm__ volatile("dmb osh" ::: "memory");
}

static uint32_t blk_read(uint32_t offset)
{
    uint32_t value = *blk_reg(offset);
    blk_barrier();
    return value;
}

static void blk_write(uint32_t offset, uint32_t value)
{
    *blk_reg(offset) = value;
    blk_barrier();
}

static void blk_log(const char *message, uint32_t value)
{
    microkit_dbg_puts(message);
    microkit_dbg_put32(value);
    microkit_dbg_puts("\n");
}

static int virtio_blk_queue_init(void)
{
    if (virtio_blk_queue_vaddr == 0 ||
        virtio_blk_queue_paddr == 0) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: DMA mapping missing\n");
        return -1;
    }

    if ((virtio_blk_queue_paddr & (VIRTIO_PAGE_SIZE - 1U)) != 0) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: DMA address is not page aligned\n");
        return -1;
    }

    if ((virtio_blk_queue_vaddr & (VIRTIO_PAGE_SIZE - 1U)) != 0) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: DMA virtual address is not aligned\n");
        return -1;
    }

    /*
     * Reset device and begin legacy VirtIO initialization.
     */
    blk_write(VIRTIO_STATUS, 0);

    blk_write(VIRTIO_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);

    blk_write(VIRTIO_STATUS,
              VIRTIO_STATUS_ACKNOWLEDGE |
              VIRTIO_STATUS_DRIVER);

    /*
     * No optional device features are enabled yet.
     */
    blk_write(VIRTIO_DEVICE_FEATURES_SEL, 0);
    uint32_t host_features = blk_read(VIRTIO_DEVICE_FEATURES);

    blk_log("INFINOS|STORAGE: host features=", host_features);

    blk_write(VIRTIO_DRIVER_FEATURES_SEL, 0);
    blk_write(VIRTIO_DRIVER_FEATURES, 0);

    /*
     * Legacy VirtIO requires the guest page size.
     */
    blk_write(VIRTIO_GUEST_PAGE_SIZE, VIRTIO_PAGE_SIZE);

    /*
     * Select request queue zero.
     */
    blk_write(VIRTIO_QUEUE_SEL, 0);

    uint32_t queue_max = blk_read(VIRTIO_QUEUE_NUM_MAX);

    blk_log("INFINOS|STORAGE: queue maximum=", queue_max);

    if (queue_max < VIRTIO_QUEUE_SIZE) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: queue maximum too small\n");
        return -1;
    }

    /*
     * Clear the dedicated DMA region before exposing it to QEMU.
     */
    volatile uint8_t *dma =
        (volatile uint8_t *)virtio_blk_queue_vaddr;

    for (uint32_t i = 0; i < VIRTIO_DMA_SIZE; i++) {
        dma[i] = 0;
    }

    blk_barrier();

    /*
     * Legacy split virtqueue:
     *
     * Descriptor table: 16 bytes per entry.
     * Available ring:   4 + 2 * queue_size bytes.
     * Used ring:        starts at the next 4 KiB boundary.
     */
    uint32_t desc_bytes = VIRTIO_QUEUE_SIZE * 16U;
    uint32_t avail_bytes = 4U + VIRTIO_QUEUE_SIZE * 2U;

    uint32_t used_offset =
        (desc_bytes + avail_bytes + VIRTIO_PAGE_SIZE - 1U)
        & ~(VIRTIO_PAGE_SIZE - 1U);

    uint32_t used_bytes = 4U + VIRTIO_QUEUE_SIZE * 8U;

    if (used_offset + used_bytes > VIRTIO_DMA_SIZE) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: queue layout exceeds DMA region\n");
        return -1;
    }

    blk_log("INFINOS|STORAGE: descriptor offset=", 0);
    blk_log("INFINOS|STORAGE: available offset=", desc_bytes);
    blk_log("INFINOS|STORAGE: used offset=", used_offset);

    /*
     * Configure the legacy queue.
     */
    blk_write(VIRTIO_QUEUE_NUM, VIRTIO_QUEUE_SIZE);
    blk_write(VIRTIO_QUEUE_ALIGN, VIRTIO_PAGE_SIZE);

    uint32_t queue_pfn =
        (uint32_t)(virtio_blk_queue_paddr >> 12);

    blk_write(VIRTIO_QUEUE_PFN, queue_pfn);

    uint32_t registered_pfn = blk_read(VIRTIO_QUEUE_PFN);

    if (registered_pfn != queue_pfn) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: queue PFN registration failed\n");
        return -1;
    }

    configured_queue_size = VIRTIO_QUEUE_SIZE;

    blk_log("INFINOS|STORAGE: queue PFN=", registered_pfn);
    blk_log("INFINOS|STORAGE: queue size=", configured_queue_size);

    /*
     * Tell the device that initialization is complete.
     */
    blk_write(VIRTIO_STATUS,
              VIRTIO_STATUS_ACKNOWLEDGE |
              VIRTIO_STATUS_DRIVER |
              VIRTIO_STATUS_DRIVER_OK);

    uint32_t status = blk_read(VIRTIO_STATUS);

    blk_log("INFINOS|STORAGE: device status=", status);

    if ((status & VIRTIO_STATUS_DRIVER_OK) == 0 ||
        (status & VIRTIO_STATUS_FAILED) != 0) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: device initialization failed\n");
        return -1;
    }

    microkit_dbg_puts(
        "INFINOS|STORAGE: queue initialization successful\n");

    return 0;
}


int virtio_blk_read_sectors(
    uint64_t first_sector,
    uint32_t sector_count,
    uint8_t *output)
{
    if (!device_ready ||
        configured_queue_size != VIRTIO_QUEUE_SIZE ||
        output == NULL ||
        sector_count == 0U ||
        sector_count > VIRTIO_MAX_READ_SECTORS ||
        first_sector >= capacity_sectors ||
        (uint64_t)sector_count > capacity_sectors - first_sector) {
        return -1;
    }

    uint32_t byte_count = sector_count * VIRTIO_SECTOR_SIZE;

    volatile uint8_t *dma =
        (volatile uint8_t *)virtio_blk_queue_vaddr;

    volatile virtio_desc_t *desc =
        (volatile virtio_desc_t *)dma;

    volatile virtio_avail_t *avail =
        (volatile virtio_avail_t *)(dma + 2048U);

    volatile virtio_used_t *used =
        (volatile virtio_used_t *)(dma + 4096U);

    volatile virtio_blk_request_t *header =
        (volatile virtio_blk_request_t *)(
            dma + VIRTIO_REQUEST_HEADER_OFFSET);

    volatile uint8_t *data =
        dma + VIRTIO_REQUEST_DATA_OFFSET;

    volatile uint8_t *request_status =
        dma + VIRTIO_REQUEST_STATUS_OFFSET;

    /*
     * The batch data buffer occupies [0x10100, 0x810100).
     * The status byte is at 0x810200, outside that range.
     *
     * Descriptor chain:
     * header -> device-written data -> device-written status.
     */
    header->type = VIRTIO_BLK_T_IN;
    header->reserved = 0U;
    header->sector = first_sector;

    *request_status = 0xFFU;

    desc[0].address =
        virtio_blk_queue_paddr + VIRTIO_REQUEST_HEADER_OFFSET;
    desc[0].length = sizeof(virtio_blk_request_t);
    desc[0].flags = VIRTIO_DESC_NEXT;
    desc[0].next = 1U;

    desc[1].address =
        virtio_blk_queue_paddr + VIRTIO_REQUEST_DATA_OFFSET;
    desc[1].length = byte_count;
    desc[1].flags = VIRTIO_DESC_NEXT | VIRTIO_DESC_WRITE;
    desc[1].next = 2U;

    desc[2].address =
        virtio_blk_queue_paddr + VIRTIO_REQUEST_STATUS_OFFSET;
    desc[2].length = 1U;
    desc[2].flags = VIRTIO_DESC_WRITE;
    desc[2].next = 0U;

    blk_barrier();

    uint16_t available_index = avail->index;
    uint16_t expected_used_index = used->index + 1U;

    avail->ring[available_index % VIRTIO_QUEUE_SIZE] = 0U;
    avail->index = available_index + 1U;

    blk_barrier();
    blk_write(VIRTIO_QUEUE_NOTIFY, 0U);

    uint32_t timeout = VIRTIO_READ_TIMEOUT;
    uint64_t wait_start = infinfs_perf_ticks();

    while (used->index != expected_used_index && timeout > 0U) {
        timeout--;
    }

    blk_barrier();
    perf_wait_ticks += infinfs_perf_ticks() - wait_start;

    if (timeout == 0U) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: sector batch read timed out\n");
        return -1;
    }

    uint16_t completed_index =
        (uint16_t)(expected_used_index - 1U);

    uint32_t completed_id =
        used->ring[completed_index % VIRTIO_QUEUE_SIZE].id;

    if (completed_id != 0U) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: unexpected used descriptor\n");
        return -1;
    }

    uint8_t status = *request_status;

    if (status != 0U) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: block batch read returned error status=");
        microkit_dbg_put32(status);
        microkit_dbg_puts("\n");
        return -1;
    }

    blk_barrier();

    uint64_t copy_start = infinfs_perf_ticks();

    /*
     * The DMA data area is 8-byte aligned and every block batch is a
     * multiple of 8 bytes. Read it as volatile 64-bit words to avoid
     * individual volatile byte loads.
     */
    const volatile uint64_t *data_words =
        (const volatile uint64_t *)(const volatile void *)data;

    if (((uintptr_t)output & 7U) == 0U) {
        /*
         * Both addresses are 8-byte aligned. Direct word transfers
         * avoid eight separate byte stores for every DMA word.
         */
        virtio_copy_word_t *destination_words =
            (virtio_copy_word_t *)(void *)output;

        uint32_t word_count = byte_count / sizeof(uint64_t);

        for (uint32_t word = 0U; word < word_count; word++) {
            destination_words[word] = data_words[word];
        }

        for (uint32_t i = word_count * sizeof(uint64_t);
             i < byte_count; i++) {
            output[i] = data[i];
        }
    } else {
        /* Preserve correctness for unaligned output buffers. */
        for (uint32_t i = 0U; i < byte_count; i++) {
            uint64_t word = data_words[i / sizeof(uint64_t)];
            output[i] = (uint8_t)(
                word >> ((i % sizeof(uint64_t)) * 8U));
        }
    }

    perf_dma_copy_ticks += infinfs_perf_ticks() - copy_start;
    perf_read_bytes += byte_count;

    if (!perf_reported &&
        perf_read_bytes >= 256ULL * 1024ULL * 1024ULL) {
        perf_reported = 1;
        microkit_dbg_puts("INFINOS|PERF: VirtIO wait ms=");
        microkit_dbg_put32(infinfs_perf_ms(perf_wait_ticks));
        microkit_dbg_puts(" DMA copy ms=");
        microkit_dbg_put32(infinfs_perf_ms(perf_dma_copy_ticks));
        microkit_dbg_puts(" bytes=");
        microkit_dbg_put32((uint32_t)perf_read_bytes);
        microkit_dbg_puts("\n");
    }

    return 0;
}


int virtio_blk_read_sector(uint64_t sector, uint8_t *output)
{
    return virtio_blk_read_sectors(sector, 1U, output);
}

int virtio_blk_write_sectors(
    uint64_t first_sector,
    uint32_t sector_count,
    const uint8_t *input)
{
    if (!device_ready ||
        configured_queue_size != VIRTIO_QUEUE_SIZE ||
        input == NULL ||
        sector_count == 0U ||
        sector_count > VIRTIO_MAX_READ_SECTORS ||
        first_sector >= capacity_sectors ||
        (uint64_t)sector_count > capacity_sectors - first_sector) {
        return -1;
    }

    uint32_t byte_count = sector_count * VIRTIO_SECTOR_SIZE;

    volatile uint8_t *dma =
        (volatile uint8_t *)virtio_blk_queue_vaddr;

    volatile virtio_desc_t *desc =
        (volatile virtio_desc_t *)dma;

    volatile virtio_avail_t *avail =
        (volatile virtio_avail_t *)(dma + 2048U);

    volatile virtio_used_t *used =
        (volatile virtio_used_t *)(dma + 4096U);

    volatile virtio_blk_request_t *header =
        (volatile virtio_blk_request_t *)(
            dma + VIRTIO_REQUEST_HEADER_OFFSET);

    volatile uint8_t *data =
        dma + VIRTIO_REQUEST_DATA_OFFSET;

    volatile uint8_t *request_status =
        dma + VIRTIO_REQUEST_STATUS_OFFSET;

    header->type = VIRTIO_BLK_T_OUT;
    header->reserved = 0U;
    header->sector = first_sector;

    /* Copy input into the dedicated VirtIO DMA buffer. */
    for (uint32_t i = 0U; i < byte_count; i++) {
        data[i] = input[i];
    }

    *request_status = 0xFFU;

    /* Header and data are device-readable; status is device-writable. */
    desc[0].address =
        virtio_blk_queue_paddr + VIRTIO_REQUEST_HEADER_OFFSET;
    desc[0].length = sizeof(virtio_blk_request_t);
    desc[0].flags = VIRTIO_DESC_NEXT;
    desc[0].next = 1U;

    desc[1].address =
        virtio_blk_queue_paddr + VIRTIO_REQUEST_DATA_OFFSET;
    desc[1].length = byte_count;
    desc[1].flags = VIRTIO_DESC_NEXT;
    desc[1].next = 2U;

    desc[2].address =
        virtio_blk_queue_paddr + VIRTIO_REQUEST_STATUS_OFFSET;
    desc[2].length = 1U;
    desc[2].flags = VIRTIO_DESC_WRITE;
    desc[2].next = 0U;

    blk_barrier();

    uint16_t available_index = avail->index;
    uint16_t expected_used_index = used->index + 1U;

    avail->ring[available_index % VIRTIO_QUEUE_SIZE] = 0U;
    avail->index = available_index + 1U;

    blk_barrier();
    blk_write(VIRTIO_QUEUE_NOTIFY, 0U);

    uint32_t timeout = VIRTIO_READ_TIMEOUT;

    while (used->index != expected_used_index && timeout > 0U) {
        timeout--;
    }

    blk_barrier();

    if (timeout == 0U) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: sector batch write timed out\n");
        return -1;
    }

    uint16_t completed_index =
        (uint16_t)(expected_used_index - 1U);

    uint32_t completed_id =
        used->ring[completed_index % VIRTIO_QUEUE_SIZE].id;

    if (completed_id != 0U) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: unexpected write descriptor\n");
        return -1;
    }

    uint8_t status = *request_status;

    if (status != 0U) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: block batch write returned error status=");
        microkit_dbg_put32(status);
        microkit_dbg_puts("\n");
        return -1;
    }

    blk_barrier();
    return 0;
}


int virtio_blk_write_sector(uint64_t sector, const uint8_t *input)
{
    return virtio_blk_write_sectors(sector, 1U, input);
}

static void virtio_blk_read_test(void)
{
    uint8_t sector[VIRTIO_SECTOR_SIZE];

    microkit_dbg_puts(
        "INFINOS|STORAGE: reading sector 0\n");

    if (virtio_blk_read_sector(0, sector) != 0) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: sector 0 read FAILED\n");
        return;
    }

    uint32_t first_word =
        (uint32_t)sector[0] |
        ((uint32_t)sector[1] << 8) |
        ((uint32_t)sector[2] << 16) |
        ((uint32_t)sector[3] << 24);

    microkit_dbg_puts(
        "INFINOS|STORAGE: sector 0 read successful\n");

    blk_log("INFINOS|STORAGE: first four bytes=", first_word);
}


uint64_t virtio_blk_capacity(void)
{
    return capacity_sectors;
}

int virtio_blk_ready(void)
{
    return device_ready;
}

void virtio_blk_probe(void)
{
    device_ready = 0;
    configured_queue_size = 0U;
    capacity_sectors = 0U;

    microkit_dbg_puts(
        "INFINOS|STORAGE: probing VirtIO block device\n");

    uint32_t magic = blk_read(VIRTIO_MAGIC);
    uint32_t version = blk_read(VIRTIO_VERSION);
    uint32_t device_id = blk_read(VIRTIO_DEVICE_ID);

    blk_log("INFINOS|STORAGE: magic=", magic);
    blk_log("INFINOS|STORAGE: version=", version);
    blk_log("INFINOS|STORAGE: device_id=", device_id);

    if (magic != VIRTIO_EXPECTED_MAGIC ||
        version != VIRTIO_EXPECTED_VERSION ||
        device_id != VIRTIO_DEVICE_BLOCK) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: invalid block device\n");
        return;
    }

    uint32_t capacity_low =
        blk_read(VIRTIO_CONFIG + VIRTIO_BLK_CAPACITY_LOW);

    uint32_t capacity_high =
        blk_read(VIRTIO_CONFIG + VIRTIO_BLK_CAPACITY_HIGH);

    capacity_sectors =
        ((uint64_t)capacity_high << 32) | capacity_low;

    uint64_t capacity_bytes =
        capacity_sectors * VIRTIO_SECTOR_SIZE;

    microkit_dbg_puts(
        "INFINOS|STORAGE: VirtIO block device detected\n");

    blk_log("INFINOS|STORAGE: capacity sectors low=",
            capacity_low);

    blk_log("INFINOS|STORAGE: capacity bytes low=",
            (uint32_t)capacity_bytes);

    microkit_dbg_puts(
        "INFINOS|STORAGE: probe successful\n");

    if (virtio_blk_queue_init() != 0) {
        microkit_dbg_puts(
            "INFINOS|STORAGE: queue setup unsuccessful\n");
        return;
    }

    device_ready = 1;
    virtio_blk_read_test();
}
