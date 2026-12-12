#include <microkit.h>
#include <stddef.h>
#include <stdint.h>

#include "task_protocol.h"
#include "task_queue.h"
#include "task_dag.h"
#include "object_store_protocol.h"
#include "object_store.h"
#include "wasm_control_protocol.h"
#include "monitor_protocol.h"
#include "filesystem_protocol.h"
#include "storage_protocol.h"
#include "console_font.h"
#include "../filesystem/filesystem.h"

uintptr_t uart_regs;
uintptr_t rtc_regs;

/* Previous benchmark samples for CPU utilisation calculations. */


/* Microkit-provided framebuffer and FW_CFG addresses. */
uintptr_t framebuffer_vaddr;
uintptr_t framebuffer_paddr;
uintptr_t fwcfg_dma_vaddr;
uintptr_t fwcfg_dma_paddr;
uintptr_t fwcfg_regs;
uintptr_t virtio_keyboard_vaddr;
uintptr_t virtio_keyboard_queue_vaddr;
uintptr_t virtio_keyboard_queue_paddr;

#define UART_DR   0x000
#define UART_FR   0x018
#define UART_IBRD 0x024
#define UART_FBRD 0x028
#define UART_LCRH 0x02C
#define UART_CR   0x030
#define UART_IMSC 0x038
#define UART_ICR  0x044
#define UART_FR_RXFE (1U << 4)
#define UART_INT_RX  (1U << 4)
#define UART_INPUT_SIZE 128U
static char uart_input[UART_INPUT_SIZE];
static size_t uart_input_length;

/* UART text editor state. */
#define EDITOR_BUFFER_SIZE INFINFS_MAX_FILE_SIZE

static struct {
    int active;
    int modified;
    char path[INFINFS_PATH_MAX];
    char text[EDITOR_BUFFER_SIZE];
    size_t length;
    size_t cursor;
    unsigned int escape_state;
    int swallow_lf;
    int exit_armed;
    int graphical;
} editor;

static int uart_upload_active;
static int wasm_staging_busy;
static size_t uart_upload_path_length;
static size_t uart_upload_size;
static size_t uart_upload_received;

#define UART_IFLS 0x034
#define UART_FR_TXFF (1U << 5)
#define UART_INT_RT (1U << 6)

static volatile uint32_t *uart_reg(uint32_t offset)
{
    return (volatile uint32_t *)(uart_regs + offset);
}

/* QEMU virt ARM PL031 real-time clock. */
#define RTC_DR   0x000U
#define RTC_MR   0x004U
#define RTC_CR   0x00CU
#define RTC_IMSC 0x010U
#define RTC_ICR  0x01CU

static volatile uint32_t *rtc_reg(uint32_t offset)
{
    return (volatile uint32_t *)(rtc_regs + offset);
}

static void rtc_start(void)
{
    *rtc_reg(RTC_CR) = 1U;
    *rtc_reg(RTC_ICR) = 1U;
    *rtc_reg(RTC_MR) = *rtc_reg(RTC_DR) + 1U;
    *rtc_reg(RTC_IMSC) = 1U;
}

static void rtc_stop(void)
{
    *rtc_reg(RTC_IMSC) = 0U;
    *rtc_reg(RTC_ICR) = 1U;
}

static void uart_putc(char c)
{
    while ((*uart_reg(UART_FR) & UART_FR_TXFF) != 0U) {
    }
    *uart_reg(UART_DR) = (uint32_t)c;
}

static void uart_puts(const char *s)
{
    while (*s != '\0') {
        if (*s == '\n') {
            uart_putc('\r');
        }
        uart_putc(*s++);
    }
}

static void uart_put_u64(uint64_t value)
{
    char digits[20];
    size_t n = 0U;

    do {
        digits[n++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value != 0U);

    while (n > 0U)
        uart_putc(digits[--n]);
}

static void uart_init(void)
{
    *uart_reg(UART_CR) = 0;
    *uart_reg(UART_IMSC) = 0;
    *uart_reg(UART_ICR) = 0x7FF;
    *uart_reg(UART_IBRD) = 13;
    *uart_reg(UART_FBRD) = 1;
    *uart_reg(UART_LCRH) = 0x70;
    *uart_reg(UART_IFLS) = 0;
    *uart_reg(UART_IMSC) = UART_INT_RX | UART_INT_RT;
    *uart_reg(UART_CR) = 0x301;
}

#define OBJECT_STORE_STAGING \
    ((uint8_t *)(uintptr_t)INFINOS_OBJECT_STORE_STAGING_ADDRESS)

#define FILESYSTEM_CONTROL_STAGING \
    ((uint8_t *)(uintptr_t)INFINFS_CONTROL_STAGING_ADDRESS)

#define WASM_CONTROL_STAGING \
    ((uint8_t *)(uintptr_t)INFINOS_WASM_CONTROL_STAGING_ADDRESS)

static uint64_t published_object_id[INFINOS_OBJECT_STORE_ID_WORDS];
static int published_object_ready;
static uint64_t published_lease_id;
static uint64_t filesystem_lease_id;

static void wait_monitor_ticks(uint64_t ticks)
{
    uint64_t start;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(start));

    while (1) {
        uint64_t now;
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
        if (now - start >= ticks) {
            break;
        }
    }
}

static int check_worker_request(uint32_t label,
                                uint32_t count,
                                uint32_t version,
                                uint32_t task_id,
                                uint32_t payload,
                                infinos_status_t expected)
{
    microkit_msginfo request = microkit_msginfo_new(label, count);

    microkit_mr_set(0, version);
    microkit_mr_set(1, task_id);
    microkit_mr_set(2, payload);

    microkit_msginfo response = microkit_ppcall(0, request);

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != 1) {
        return 0;
    }

    infinos_task_response_t result = {
        .status = (infinos_status_t)microkit_mr_get(0)
    };

    return result.status == expected;
}


static int check_worker_queue_request(
    uint32_t operation,
    uint32_t arg1,
    uint32_t arg2,
    infinos_status_t expected_status,
    uint32_t *response_id,
    uint32_t *response_value,
    uint32_t *response_extra)
{
    microkit_mr_set(0, INFINOS_PROTOCOL_VERSION);
    microkit_mr_set(1, operation);
    microkit_mr_set(2, arg1);
    microkit_mr_set(3, arg2);

    microkit_msginfo response = microkit_ppcall(
        0,
        microkit_msginfo_new(
            INFINOS_MSG_TASK_QUEUE,
            INFINOS_TASK_QUEUE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_TASK_QUEUE_RESPONSE_WORDS) {
        return 0;
    }

    uint32_t status = (uint32_t)microkit_mr_get(0);
    uint32_t id = (uint32_t)microkit_mr_get(1);
    uint32_t value = (uint32_t)microkit_mr_get(2);
    uint32_t extra = (uint32_t)microkit_mr_get(3);

    if (status != expected_status) {
        return 0;
    }

    if (response_id != NULL) {
        *response_id = id;
    }
    if (response_value != NULL) {
        *response_value = value;
    }
    if (response_extra != NULL) {
        *response_extra = extra;
    }

    return 1;
}


static int get_worker_task_stats(
    uint32_t stats[INFINOS_TASK_STATS_RESPONSE_WORDS])
{
    if (stats == NULL) {
        return 0;
    }

    microkit_mr_set(0, INFINOS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_TASK_OP_STATS);
    microkit_mr_set(2, 0U);
    microkit_mr_set(3, 0U);

    microkit_msginfo response = microkit_ppcall(
        0,
        microkit_msginfo_new(
            INFINOS_MSG_TASK_QUEUE,
            INFINOS_TASK_QUEUE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_TASK_STATS_RESPONSE_WORDS) {
        return 0;
    }

    for (uint32_t i = 0U; i < INFINOS_TASK_STATS_RESPONSE_WORDS; i++) {
        stats[i] = (uint32_t)microkit_mr_get((seL4_Uint8)i);
    }

    return stats[0] == INFINOS_STATUS_OK;
}


static int check_worker_dag_request(
    uint32_t operation,
    uint32_t arg1,
    uint32_t arg2,
    uint32_t arg3,
    uint32_t arg4,
    infinos_status_t expected_status,
    uint32_t *response_id,
    uint32_t *response_value,
    uint32_t *response_extra)
{
    microkit_mr_set(0, INFINOS_PROTOCOL_VERSION);
    microkit_mr_set(1, operation);
    microkit_mr_set(2, arg1);
    microkit_mr_set(3, arg2);
    microkit_mr_set(4, arg3);
    microkit_mr_set(5, arg4);

    microkit_msginfo response = microkit_ppcall(
        0,
        microkit_msginfo_new(
            INFINOS_MSG_TASK_DAG,
            INFINOS_TASK_DAG_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_TASK_DAG_RESPONSE_WORDS) {
        return 0;
    }

    uint32_t status = (uint32_t)microkit_mr_get(0);
    uint32_t id = (uint32_t)microkit_mr_get(1);
    uint32_t value = (uint32_t)microkit_mr_get(2);
    uint32_t extra = (uint32_t)microkit_mr_get(3);

    if (status != expected_status) {
        return 0;
    }

    if (response_id != NULL) {
        *response_id = id;
    }
    if (response_value != NULL) {
        *response_value = value;
    }
    if (response_extra != NULL) {
        *response_extra = extra;
    }

    return 1;
}


static uint32_t monitor_malformed_request(
    seL4_Word label, seL4_Word version,
    seL4_Word operation, seL4_Word count)
{
    microkit_mr_set(0, version);
    microkit_mr_set(1, operation);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_MONITOR_CHANNEL,
        microkit_msginfo_new(label, count));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_MONITOR_RESPONSE_WORDS) {
        return INFINOS_MONITOR_STATUS_INVALID;
    }

    return (uint32_t)microkit_mr_get(0);
}

static int monitor_get_process_stats(
    uint64_t values[INFINOS_MONITOR_PROCESS_STATS_WORDS])
{
    microkit_mr_set(0, INFINOS_MONITOR_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_MONITOR_OP_GET_PROCESS_STATS);

    microkit_dbg_puts("CTRL: sending process stats request\n");

    microkit_msginfo response = microkit_ppcall(
        INFINOS_MONITOR_CHANNEL,
        microkit_msginfo_new(INFINOS_MONITOR_MSG, 2U));


    microkit_dbg_puts("CTRL: response label=");
    microkit_dbg_put32(microkit_msginfo_get_label(response));
    microkit_dbg_puts(" count=");
    microkit_dbg_put32(microkit_msginfo_get_count(response));
    microkit_dbg_puts("\n");

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_MONITOR_PROCESS_STATS_WORDS) {
        return 0;
    }

    for (uint32_t i = 0;
         i < INFINOS_MONITOR_PROCESS_STATS_WORDS; i++) {
        values[i] = microkit_mr_get(i);
    }

    if (values[0] != INFINOS_MONITOR_STATUS_OK) {
        return 0;
    }


    return 1;
}

static uint32_t monitor_authorize_raw(
    const uint64_t object_id[4], uint32_t permissions,
    uint64_t duration_ticks)
{
    microkit_mr_set(0, INFINOS_MONITOR_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_MONITOR_OP_AUTHORIZE);

    for (uint32_t i = 0; i < 4U; i++) {
        microkit_mr_set((seL4_Uint8)(i + 2U), object_id[i]);
    }

    microkit_mr_set(6, permissions);
    microkit_mr_set(7, duration_ticks);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_MONITOR_CHANNEL,
        microkit_msginfo_new(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_AUTHORIZE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0) {
        return INFINOS_MONITOR_STATUS_INVALID;
    }

    uint32_t status = (uint32_t)microkit_mr_get(0);
    seL4_Word response_count = microkit_msginfo_get_count(response);

    if ((status == INFINOS_MONITOR_STATUS_OK &&
         response_count != INFINOS_MONITOR_AUTHORIZE_RESPONSE_WORDS) ||
        (status != INFINOS_MONITOR_STATUS_OK &&
         response_count != INFINOS_MONITOR_RESPONSE_WORDS)) {
        return INFINOS_MONITOR_STATUS_INVALID;
    }

    return status;
}

static uint32_t monitor_authorize_capture(
    const uint64_t object_id[4], uint64_t *lease_id_out)
{
    microkit_mr_set(0, INFINOS_MONITOR_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_MONITOR_OP_AUTHORIZE);

    for (uint32_t i = 0; i < 4U; i++) {
        microkit_mr_set((seL4_Uint8)(i + 2U), object_id[i]);
    }

    microkit_mr_set(6, INFINOS_MONITOR_PERMISSION_READ);
    microkit_mr_set(7, INFINOS_MONITOR_MAX_LEASE_TICKS);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_MONITOR_CHANNEL,
        microkit_msginfo_new(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_AUTHORIZE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0) {
        return INFINOS_MONITOR_STATUS_INVALID;
    }

    uint32_t status = (uint32_t)microkit_mr_get(0);
    seL4_Word response_count = microkit_msginfo_get_count(response);

    if (status == INFINOS_MONITOR_STATUS_OK) {
        if (response_count != INFINOS_MONITOR_AUTHORIZE_RESPONSE_WORDS) {
            return INFINOS_MONITOR_STATUS_INVALID;
        }
        if (lease_id_out != NULL) {
            *lease_id_out = microkit_mr_get(1);
        }
    } else if (response_count != INFINOS_MONITOR_RESPONSE_WORDS) {
        return INFINOS_MONITOR_STATUS_INVALID;
    }

    return status;
}

static uint32_t monitor_revoke_raw(
    uint64_t lease_id, const uint64_t object_id[4])
{
    microkit_mr_set(0, INFINOS_MONITOR_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_MONITOR_OP_REVOKE_LEASE);
    microkit_mr_set(2, lease_id);

    for (uint32_t i = 0; i < 4U; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), object_id[i]);
    }

    microkit_msginfo response = microkit_ppcall(
        INFINOS_MONITOR_CHANNEL,
        microkit_msginfo_new(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_REVOKE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_MONITOR_RESPONSE_WORDS) {
        return INFINOS_MONITOR_STATUS_INVALID;
    }

    return (uint32_t)microkit_mr_get(0);
}

static uint32_t monitor_validate(const uint64_t object_id[4])
{
    if (published_lease_id == 0U) {
        return INFINOS_MONITOR_STATUS_NOT_FOUND;
    }

    microkit_mr_set(0, INFINOS_MONITOR_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_MONITOR_OP_VALIDATE_LEASE);
    microkit_mr_set(2, published_lease_id);

    for (uint32_t i = 0; i < 4U; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), object_id[i]);
    }

    microkit_msginfo response = microkit_ppcall(
        INFINOS_MONITOR_CHANNEL,
        microkit_msginfo_new(INFINOS_MONITOR_MSG,
                             INFINOS_MONITOR_VALIDATE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_MONITOR_RESPONSE_WORDS) {
        return INFINOS_MONITOR_STATUS_INVALID;
    }

    return (uint32_t)microkit_mr_get(0);
}


static uint32_t monitor_revoke(const uint64_t object_id[4])
{
    if (published_lease_id == 0U) {
        return INFINOS_MONITOR_STATUS_NOT_FOUND;
    }

    microkit_mr_set(0, INFINOS_MONITOR_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_MONITOR_OP_REVOKE_LEASE);
    microkit_mr_set(2, published_lease_id);

    for (uint32_t i = 0; i < 4U; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), object_id[i]);
    }

    microkit_msginfo response = microkit_ppcall(
        INFINOS_MONITOR_CHANNEL,
        microkit_msginfo_new(INFINOS_MONITOR_MSG,
                             INFINOS_MONITOR_REVOKE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_MONITOR_RESPONSE_WORDS) {
        return INFINOS_MONITOR_STATUS_INVALID;
    }

    return (uint32_t)microkit_mr_get(0);
}

static int monitor_authorize_object(
    const infinos_object_id_t object_id, uint64_t duration_ticks,
    uint64_t *lease_id_out)
{
    if (lease_id_out == NULL) return 0;
    *lease_id_out = 0U;

    microkit_mr_set(0, INFINOS_MONITOR_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_MONITOR_OP_AUTHORIZE);

    for (uint32_t i = 0; i < 4U; i++) {
        uint64_t word = 0U;
        for (uint32_t byte = 0; byte < 8U; byte++) {
            word |= (uint64_t)object_id[i * 8U + byte] << (byte * 8U);
        }
        microkit_mr_set((seL4_Uint8)(i + 2U), word);
    }

    microkit_mr_set(6, INFINOS_MONITOR_PERMISSION_READ);
    microkit_mr_set(7, duration_ticks);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_MONITOR_CHANNEL,
        microkit_msginfo_new(INFINOS_MONITOR_MSG,
                             INFINOS_MONITOR_AUTHORIZE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_MONITOR_AUTHORIZE_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_MONITOR_STATUS_OK) {
        return 0;
    }

    *lease_id_out = microkit_mr_get(1);
    return *lease_id_out != 0U;
}

static int monitor_authorize_published_object(uint64_t duration_ticks)
{
    infinos_object_id_t object_id;
    for (uint32_t i = 0; i < 32U; i++) {
        object_id[i] = (uint8_t)(
            published_object_id[i / 8U] >> ((i % 8U) * 8U));
    }
    return monitor_authorize_object(
        object_id, duration_ticks, &published_lease_id);
}

static int object_store_expect_denied(
    uint64_t lease_id,
    const uint64_t object_id[INFINOS_OBJECT_STORE_ID_WORDS],
    size_t size)
{
    const uint8_t sentinel = 0xA5U;

    for (size_t i = 0; i < size; i++) {
        OBJECT_STORE_STAGING[i] = sentinel;
    }

    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_GET);
    microkit_mr_set(2, lease_id);

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), object_id[i]);
    }

    microkit_msginfo response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(INFINOS_OBJECT_STORE_MSG,
                             INFINOS_OBJECT_STORE_GET_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != 1U ||
        microkit_mr_get(0) != INFINOS_OBJECT_STORE_STATUS_DENIED) {
        return 0;
    }

    for (size_t i = 0; i < size; i++) {
        if (OBJECT_STORE_STAGING[i] != sentinel) {
            return 0;
        }
    }

    return 1;
}

static int object_store_expect_invalid(
    uint32_t label,
    uint32_t version,
    uint32_t operation,
    uint32_t count,
    uint64_t size)
{
    microkit_mr_set(0, version);
    microkit_mr_set(1, operation);
    microkit_mr_set(2, size);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(label, count));

    return microkit_msginfo_get_label(response) == 0 &&
           microkit_msginfo_get_count(response) == 1U &&
           microkit_mr_get(0) == INFINOS_OBJECT_STORE_STATUS_INVALID;
}

static int test_object_store(void)
{
    if (monitor_malformed_request(
            INFINOS_MONITOR_MSG + 1U,
            INFINOS_MONITOR_PROTOCOL_VERSION,
            INFINOS_MONITOR_OP_VALIDATE_LEASE,
            INFINOS_MONITOR_VALIDATE_REQUEST_WORDS) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: invalid label\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: invalid label\n");

    if (monitor_malformed_request(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_PROTOCOL_VERSION + 1U,
            INFINOS_MONITOR_OP_VALIDATE_LEASE,
            INFINOS_MONITOR_VALIDATE_REQUEST_WORDS) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: invalid version\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: invalid version\n");

    if (monitor_malformed_request(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_PROTOCOL_VERSION,
            99U,
            INFINOS_MONITOR_VALIDATE_REQUEST_WORDS) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: invalid operation\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: invalid operation\n");

    if (monitor_malformed_request(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_PROTOCOL_VERSION,
            INFINOS_MONITOR_OP_VALIDATE_LEASE,
            INFINOS_MONITOR_VALIDATE_REQUEST_WORDS - 1U) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: short request\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: short request\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG + 1U,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT, 3U, 16U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: invalid label\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: invalid label\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION + 1U,
            INFINOS_OBJECT_STORE_OP_PUT, 3U, 16U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: invalid version\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: invalid version\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS - 1U, 16U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: short PUT\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: short PUT\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_GET,
            INFINOS_OBJECT_STORE_GET_REQUEST_WORDS - 1U, 0U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: short GET\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: short GET\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS,
            INFINOS_OBJECT_STORE_STAGING_SIZE + 1U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: oversized PUT\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: oversized PUT\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            99U, 2U, 0U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: unknown operation\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: unknown operation\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG + 1U,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT, 3U, 16U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: invalid label\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: invalid label\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION + 1U,
            INFINOS_OBJECT_STORE_OP_PUT, 3U, 16U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: invalid version\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: invalid version\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS - 1U, 16U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: short PUT\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: short PUT\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_GET,
            INFINOS_OBJECT_STORE_GET_REQUEST_WORDS - 1U, 0U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: short GET\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: short GET\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS,
            INFINOS_OBJECT_STORE_STAGING_SIZE + 1U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: oversized PUT\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: oversized PUT\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            99U, 2U, 0U)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: FAIL: unknown operation\n");
        return 0;
    }
    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: unknown operation\n");

    static const uint8_t sample[] = {
        'I', 'n', 'f', 'i', 'n', 'O', 'S', 0,
        'i', 'm', 'm', 'u', 't', 'a', 'b', 'l', 'e'
    };

    /*
     * SHA-256("InfinOS\\0immutable"), represented in digest byte order.
     * This lets us look up the same object before attempting to publish it.
     */
    static const uint8_t expected_object_id[32] = {
        0x70, 0xb4, 0x01, 0x07, 0x0c, 0x85, 0xbc, 0x49,
        0xa0, 0xca, 0xe2, 0x00, 0x68, 0x7d, 0xdc, 0xdb,
        0x3a, 0x7a, 0x98, 0xe2, 0x14, 0xed, 0x86, 0x70,
        0x35, 0x53, 0xf6, 0x30, 0xcf, 0xe2, 0x6a, 0xe6
    };

    for (uint32_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        uint64_t word = 0U;
        for (uint32_t byte = 0; byte < 8U; byte++) {
            word |= (uint64_t)expected_object_id[i * 8U + byte]
                    << (byte * 8U);
        }
        published_object_id[i] = word;
    }

    uint64_t recovery_lease_id = 0U;
    if (!monitor_authorize_object(
            expected_object_id,
            INFINOS_MONITOR_COUNTER_HZ * 60U,
            &recovery_lease_id)) {
        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: recovery authorization\n");
        return 0;
    }

    /* Look up the deterministic object before any PUT can create it. */
    for (size_t i = 0; i < sizeof(sample); i++) {
        OBJECT_STORE_STAGING[i] = 0U;
    }

    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_GET);
    microkit_mr_set(2, recovery_lease_id);

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), published_object_id[i]);
    }

    microkit_msginfo recovery_response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(INFINOS_OBJECT_STORE_MSG,
                             INFINOS_OBJECT_STORE_GET_REQUEST_WORDS));

    /*
     * Preserve the GET response before the monitor revoke PPCALL
     * overwrites the shared message registers.
     */
    uint32_t recovery_response_label =
        microkit_msginfo_get_label(recovery_response);
    uint32_t recovery_status = (uint32_t)microkit_mr_get(0);
    uint32_t recovery_size = (uint32_t)microkit_mr_get(1);
    uint32_t recovery_count =
        microkit_msginfo_get_count(recovery_response);

    /*
     * GET is the only operation in this recovery flow that needs the
     * read lease. Release it before first-boot persistence can take time.
     */
    uint32_t revoke_status = monitor_revoke_raw(
        recovery_lease_id, published_object_id);

    uart_puts("INFINOS|MONITOR_TEST: recovery revoke status=");
    uart_put_u64(revoke_status);
    uart_puts("\n");

    if (revoke_status != INFINOS_MONITOR_STATUS_OK) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: recovery lease cleanup\n");
        return 0;
    }

    if (recovery_response_label != 0) {
        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: recovery GET label\n");
        return 0;
    }

    if (recovery_status == INFINOS_OBJECT_STORE_STATUS_OK) {
        if (recovery_count != INFINOS_OBJECT_STORE_GET_RESPONSE_WORDS ||
            recovery_size != sizeof(sample)) {
            uart_puts(
                "INFINOS|OBJECT_STORE_TEST: FAIL: recovered size\n");
            return 0;
        }

        for (size_t i = 0; i < sizeof(sample); i++) {
            if (OBJECT_STORE_STAGING[i] != sample[i]) {
                uart_puts(
                    "INFINOS|OBJECT_STORE_TEST: FAIL: recovered content\n");
                return 0;
            }
        }

        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: RECOVERY PASS: existing object verified\n");
    } else if (recovery_status == INFINOS_OBJECT_STORE_STATUS_NOT_FOUND) {
        if (recovery_count != 1U) {
            uart_puts(
                "INFINOS|OBJECT_STORE_TEST: FAIL: NOT_FOUND response shape\n");
            return 0;
        }

        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: first boot; object not found\n");

        for (size_t i = 0; i < sizeof(sample); i++) {
            OBJECT_STORE_STAGING[i] = sample[i];
        }

        microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
        microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_PUT);
        microkit_mr_set(2, sizeof(sample));

        microkit_msginfo put_response = microkit_ppcall(
            INFINOS_OBJECT_STORE_CHANNEL,
            microkit_msginfo_new(INFINOS_OBJECT_STORE_MSG,
                                 INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS));

        if (microkit_msginfo_get_label(put_response) != 0 ||
            microkit_msginfo_get_count(put_response) !=
                INFINOS_OBJECT_STORE_PUT_RESPONSE_WORDS ||
            microkit_mr_get(0) != INFINOS_OBJECT_STORE_STATUS_OK) {
            uart_puts(
                "INFINOS|OBJECT_STORE_TEST: FAIL: initial PUT\n");
            return 0;
        }

        for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
            if (microkit_mr_get((seL4_Uint8)(i + 1U)) !=
                published_object_id[i]) {
                uart_puts(
                    "INFINOS|OBJECT_STORE_TEST: FAIL: unexpected object ID\n");
                return 0;
            }
        }

        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: initial object persisted\n");
    } else {
        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: unexpected recovery status\n");
        uart_puts("INFINOS|OBJECT_STORE_TEST: recovery status="); uart_put_u64(recovery_status); uart_puts("\n");
        return 0;
    }

    published_object_ready = 1;

    const uint64_t zero_object_id[4] = {0U, 0U, 0U, 0U};

    if (monitor_authorize_raw(
            published_object_id, 0U,
            INFINOS_MONITOR_COUNTER_HZ) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: invalid permissions\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: invalid permissions\n");

    if (monitor_authorize_raw(
            zero_object_id, INFINOS_MONITOR_PERMISSION_READ,
            INFINOS_MONITOR_COUNTER_HZ) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: zero object ID\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: zero object ID\n");

    if (monitor_authorize_raw(
            published_object_id, INFINOS_MONITOR_PERMISSION_READ,
            0U) != INFINOS_MONITOR_STATUS_INVALID) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: zero duration\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: zero duration\n");

    if (monitor_authorize_raw(
            published_object_id, INFINOS_MONITOR_PERMISSION_READ,
            INFINOS_MONITOR_MAX_LEASE_TICKS + 1U) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: excessive duration\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: excessive duration\n");

    uint64_t capacity_lease_ids[INFINOS_MONITOR_MAX_LEASES];
    uint32_t capacity_lease_count = 0U;

    for (uint32_t i = 0; i < INFINOS_MONITOR_MAX_LEASES; i++) {
        uint32_t status = monitor_authorize_capture(
            published_object_id, &capacity_lease_ids[i]);

        if (status != INFINOS_MONITOR_STATUS_OK ||
            capacity_lease_ids[i] == 0U) {
            uart_puts(
                "INFINOS|MONITOR_TEST: FAIL: lease allocation index=");
            microkit_dbg_put32(i);
            uart_puts(" status=");
            microkit_dbg_put32(status);
            uart_puts("\n");

            for (uint32_t j = 0U; j < capacity_lease_count; j++) {
                (void)monitor_revoke_raw(
                    capacity_lease_ids[j], published_object_id);
            }
            return 0;
        }

        capacity_lease_count++;
    }

    if (monitor_authorize_capture(published_object_id, NULL) !=
        INFINOS_MONITOR_STATUS_DENIED) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: lease table capacity\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: lease table capacity\n");

    if (monitor_revoke_raw(capacity_lease_ids[0], published_object_id) !=
        INFINOS_MONITOR_STATUS_OK) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: capacity revoke\n");
        return 0;
    }

    uint64_t replacement_lease_id = 0U;
    if (monitor_authorize_capture(
            published_object_id, &replacement_lease_id) !=
            INFINOS_MONITOR_STATUS_OK ||
        replacement_lease_id == 0U) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: capacity slot reuse\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: PASS: revoked slot reused\n");

    for (uint32_t i = 1; i < INFINOS_MONITOR_MAX_LEASES; i++) {
        if (monitor_revoke_raw(capacity_lease_ids[i], published_object_id) !=
            INFINOS_MONITOR_STATUS_OK) {
            uart_puts("INFINOS|MONITOR_TEST: FAIL: capacity cleanup\n");
            return 0;
        }
    }
    if (monitor_revoke_raw(replacement_lease_id, published_object_id) !=
        INFINOS_MONITOR_STATUS_OK) {
        uart_puts("INFINOS|MONITOR_TEST: FAIL: replacement cleanup\n");
        return 0;
    }

    uart_puts("INFINOS|MONITOR_TEST: PASS: capacity cleanup\n");

    if (!monitor_authorize_published_object(INFINOS_MONITOR_COUNTER_HZ * 5U)) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: authorize published object\n");
        return 0;
    }

    uint64_t mismatched_id[4];
    for (uint32_t i = 0; i < 4U; i++) {
        mismatched_id[i] = published_object_id[i];
    }
    mismatched_id[0] ^= 1U;

    if (monitor_validate(mismatched_id) !=
        INFINOS_MONITOR_STATUS_DENIED) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: object mismatch denial\n");
        return 0;
    }

    uart_puts(
        "INFINOS|MONITOR_TEST: PASS: object mismatch denied\n");

    if (monitor_validate(published_object_id) !=
        INFINOS_MONITOR_STATUS_OK) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: valid lease\n");
        return 0;
    }

    uart_puts(
        "INFINOS|MONITOR_TEST: PASS: valid lease\n");

    uint64_t revoked_lease_id = published_lease_id;

    if (monitor_revoke(published_object_id) !=
        INFINOS_MONITOR_STATUS_OK ||
        monitor_validate(published_object_id) !=
            INFINOS_MONITOR_STATUS_NOT_FOUND) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: lease revocation\n");
        return 0;
    }

    uart_puts(
        "INFINOS|MONITOR_TEST: PASS: lease revoked\n");

    if (!object_store_expect_denied(
            revoked_lease_id, published_object_id, sizeof(sample))) {
        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: revoked lease denial\n");
        return 0;
    }
    uart_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: revoked lease denied; staging unchanged\n");

    if (!monitor_authorize_published_object(INFINOS_MONITOR_COUNTER_HZ * 5U)) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: reauthorize after revoke\n");
        return 0;
    }

    if (!monitor_authorize_published_object(INFINOS_MONITOR_COUNTER_HZ)) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: short lease authorization\n");
        return 0;
    }

    uint64_t expired_lease_id = published_lease_id;
    uart_puts("INFINOS|MONITOR_TEST: waiting for expiry\n");
    wait_monitor_ticks(INFINOS_MONITOR_COUNTER_HZ + 1000U);
    uart_puts("INFINOS|MONITOR_TEST: expiry wait finished\n");

    if (monitor_validate(published_object_id) !=
        INFINOS_MONITOR_STATUS_EXPIRED) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: lease expiry\n");
        return 0;
    }

    uart_puts(
        "INFINOS|MONITOR_TEST: PASS: lease expired\n");

    if (!object_store_expect_denied(
            expired_lease_id, published_object_id, sizeof(sample))) {
        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: expired lease denial\n");
        return 0;
    }
    uart_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: expired lease denied; staging unchanged\n");

    uart_puts("INFINOS|MONITOR_TEST: renewing after expiry\n");
    if (!monitor_authorize_published_object(
            INFINOS_MONITOR_COUNTER_HZ * 5U)) {
        uart_puts(
            "INFINOS|MONITOR_TEST: FAIL: renew after expiry\n");
        return 0;
    }
    uart_puts("INFINOS|MONITOR_TEST: renewal completed\n");

    if (!object_store_expect_denied(
            0U, published_object_id, sizeof(sample))) {
        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: zero lease denial\n");
        return 0;
    }
    uart_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: zero lease denied; staging unchanged\n");

    uint64_t forged_lease_id =
        published_lease_id == 1U ? 2U : published_lease_id ^ 1U;

    if (!object_store_expect_denied(
            forged_lease_id, published_object_id, sizeof(sample))) {
        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: forged lease denial\n");
        return 0;
    }
    uart_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: forged lease denied; staging unchanged\n");

    uart_puts("INFINOS|OBJECT_STORE_TEST: PASS: zero and forged lease denied\n");

    /* Clear staging to prove GET repopulates it. */
    for (size_t i = 0; i < sizeof(sample); i++) {
        OBJECT_STORE_STAGING[i] = 0;
    }

    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_GET);
    microkit_mr_set(2, published_lease_id);

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), published_object_id[i]);
    }

    microkit_msginfo get_response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(INFINOS_OBJECT_STORE_MSG,
                             INFINOS_OBJECT_STORE_GET_REQUEST_WORDS));

    if (microkit_msginfo_get_label(get_response) != 0 ||
        microkit_msginfo_get_count(get_response) !=
            INFINOS_OBJECT_STORE_GET_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_OBJECT_STORE_STATUS_OK ||
        microkit_mr_get(1) != sizeof(sample)) {
        uart_puts("INFINOS|OBJECT_STORE_TEST: GET response label/count/status/size = ");
        microkit_dbg_put32(microkit_msginfo_get_label(get_response));
        microkit_dbg_put32(microkit_msginfo_get_count(get_response));
        microkit_dbg_put32((uint32_t)microkit_mr_get(0));
        microkit_dbg_put32((uint32_t)microkit_mr_get(1));
        return 0;
    }

    for (size_t i = 0; i < sizeof(sample); i++) {
        if (OBJECT_STORE_STAGING[i] != sample[i]) {
            uart_puts(
                "INFINOS|OBJECT_STORE_TEST: FAIL: GET data mismatch offset=");
            microkit_dbg_put32((uint32_t)i);
            uart_puts(" expected=");
            microkit_dbg_put32(sample[i]);
            uart_puts(" actual=");
            microkit_dbg_put32(OBJECT_STORE_STAGING[i]);
            uart_puts("\n");
            return 0;
        }
    }

    uart_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: GET data matches published object\n");

    if (!monitor_authorize_published_object(
            INFINOS_MONITOR_MAX_LEASE_TICKS)) {
        uart_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: final lease authorization; lease id=");
        microkit_dbg_put32((uint32_t)(published_lease_id >> 32));
        microkit_dbg_put32((uint32_t)published_lease_id);
        uart_puts("\n");
        return 0;
    }

    uart_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: final lease authorized; lease id=");
    microkit_dbg_put32((uint32_t)(published_lease_id >> 32));
        microkit_dbg_put32((uint32_t)published_lease_id);
    uart_puts("\n");
    return 1;
}

static microkit_msginfo wasm_control_respond(uint32_t status, uint32_t size)
{
    microkit_mr_set(0, status);
    microkit_mr_set(1, size);

    return microkit_msginfo_new(
        0, INFINOS_WASM_CONTROL_RESPONSE_WORDS);
}

microkit_msginfo protected(microkit_channel ch, microkit_msginfo msginfo)
{
    if (ch != INFINOS_WASM_CONTROL_SERVER_CHANNEL ||
        microkit_msginfo_get_label(msginfo) != INFINOS_WASM_CONTROL_MSG ||
        microkit_msginfo_get_count(msginfo) !=
            INFINOS_WASM_CONTROL_REQUEST_WORDS) {
        return wasm_control_respond(
            INFINOS_WASM_CONTROL_STATUS_INVALID, 0);
    }

    if (microkit_mr_get(0) !=
            INFINOS_WASM_CONTROL_PROTOCOL_VERSION ||
        microkit_mr_get(1) !=
            INFINOS_WASM_CONTROL_OP_OBJECT_GET) {
        return wasm_control_respond(
            INFINOS_WASM_CONTROL_STATUS_INVALID, 0);
    }

    if (!published_object_ready) {
        return wasm_control_respond(
            INFINOS_WASM_CONTROL_STATUS_NOT_READY, 0);
    }

    for (size_t i = 0; i < INFINOS_WASM_CONTROL_ID_WORDS; i++) {
        if (microkit_mr_get((seL4_Uint8)(i + 2U)) !=
            published_object_id[i]) {
            microkit_dbg_puts("INFINOS|WASM: object ID mismatch\n");
            return wasm_control_respond(
                INFINOS_WASM_CONTROL_STATUS_DENIED, 0);
        }
    }

    uint64_t capacity = microkit_mr_get(6);

    if (capacity == 0 ||
        capacity > INFINOS_WASM_CONTROL_MAX_TRANSFER) {
        return wasm_control_respond(
            INFINOS_WASM_CONTROL_STATUS_CAPACITY, 0);
    }

    uint32_t lease_status = monitor_validate(published_object_id); if (lease_status !=
        INFINOS_MONITOR_STATUS_OK) {
        microkit_dbg_puts("INFINOS|WASM: monitor status = "); microkit_dbg_put32(lease_status); microkit_dbg_puts("\n");
        microkit_dbg_puts("INFINOS|WASM: monitor lease validation denied\n");
        return wasm_control_respond(
            INFINOS_WASM_CONTROL_STATUS_DENIED, 0);
    }

    /* Ask the Object Store to retrieve the authorized object. */
    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_GET);
    microkit_mr_set(2, published_lease_id);

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), published_object_id[i]);
    }

    microkit_msginfo store_response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(INFINOS_OBJECT_STORE_MSG,
                             INFINOS_OBJECT_STORE_GET_REQUEST_WORDS));

    if (microkit_msginfo_get_label(store_response) != 0 ||
        microkit_msginfo_get_count(store_response) !=
            INFINOS_OBJECT_STORE_GET_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_OBJECT_STORE_STATUS_OK) {
        return wasm_control_respond(
            INFINOS_WASM_CONTROL_STATUS_STORE_ERROR, 0);
    }

    uint64_t object_size = microkit_mr_get(1);

    if (object_size > capacity) {
        return wasm_control_respond(
            INFINOS_WASM_CONTROL_STATUS_CAPACITY, 0);
    }

    if (object_size > INFINOS_OBJECT_STORE_STAGING_SIZE ||
        object_size > INFINOS_WASM_CONTROL_STAGING_SIZE) {
        return wasm_control_respond(
            INFINOS_WASM_CONTROL_STATUS_STORE_ERROR, 0);
    }

    /* Copy across the two separately protected staging regions. */
    for (size_t i = 0; i < (size_t)object_size; i++) {
        WASM_CONTROL_STAGING[i] = OBJECT_STORE_STAGING[i];
    }

    return wasm_control_respond(
        INFINOS_WASM_CONTROL_STATUS_OK, (uint32_t)object_size);
}

static uint32_t ipc_tests_passed;
static uint32_t ipc_tests_failed;

#define CHECK_IPC(name, label, count, version, task, payload, expected) \
    do { \
        if (check_worker_request(label, count, version, task, payload, \
                                 expected)) { \
            ipc_tests_passed++; \
        } else { \
            ipc_tests_failed++; \
            microkit_dbg_puts("INFINOS|IPC_TEST: FAIL: " name "\n"); \
        } \
    } while (0)


static int check_worker_result_request(
    uint32_t label,
    uint32_t request_id,
    infinos_status_t expected_status,
    uint32_t *response_id,
    uint32_t *response_value,
    uint32_t *response_extra)
{
    if ((label != INFINOS_MSG_TASK_QUEUE &&
         label != INFINOS_MSG_TASK_DAG) ||
        !published_object_ready || request_id == 0U) {
        return 0;
    }

    microkit_mr_set(0, INFINOS_PROTOCOL_VERSION);
    microkit_mr_set(1,
        label == INFINOS_MSG_TASK_QUEUE
            ? INFINOS_TASK_OP_COMMIT_RESULT
            : INFINOS_DAG_OP_COMMIT_RESULT);
    microkit_mr_set(2, request_id);

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), published_object_id[i]);
    }

    microkit_msginfo response = microkit_ppcall(
        0,
        microkit_msginfo_new(label, INFINOS_TASK_RESULT_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_TASK_QUEUE_RESPONSE_WORDS) {
        return 0;
    }

    uint32_t status = (uint32_t)microkit_mr_get(0);
    uint32_t id = (uint32_t)microkit_mr_get(1);
    uint32_t value = (uint32_t)microkit_mr_get(2);
    uint32_t extra = (uint32_t)microkit_mr_get(3);

    if (status != expected_status) {
        return 0;
    }

    if (response_id != NULL) {
        *response_id = id;
    }
    if (response_value != NULL) {
        *response_value = value;
    }
    if (response_extra != NULL) {
        *response_extra = extra;
    }

    return 1;
}


static int check_worker_get_result(
    uint32_t label, uint32_t request_id,
    infinos_status_t expected_status,
    infinos_object_id_t object_id)
{
    if ((label != INFINOS_MSG_TASK_QUEUE &&
         label != INFINOS_MSG_TASK_DAG) || request_id == 0U) {
        return 0;
    }

    microkit_mr_set(0, INFINOS_PROTOCOL_VERSION);
    microkit_mr_set(1, label == INFINOS_MSG_TASK_QUEUE
        ? INFINOS_TASK_OP_GET_RESULT : INFINOS_DAG_OP_GET_RESULT);
    microkit_mr_set(2, request_id);

    for (uint32_t i = 3U; i < 7U; i++) {
        microkit_mr_set((seL4_Uint8)i, 0U);
    }

    microkit_msginfo response = microkit_ppcall(
        0, microkit_msginfo_new(label, INFINOS_TASK_RESULT_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_TASK_RESULT_RESPONSE_WORDS ||
        microkit_mr_get(0) != expected_status ||
        microkit_mr_get(1) != request_id) {
        return 0;
    }

    if (expected_status != INFINOS_STATUS_OK) {
        return 1;
    }

    for (uint32_t word = 0U; word < 4U; word++) {
        uint64_t value = microkit_mr_get((seL4_Uint8)(word + 2U));
        for (uint32_t byte = 0U; byte < 8U; byte++) {
            object_id[word * 8U + byte] =
                (uint8_t)(value >> (byte * 8U));
        }
    }

    return 1;
}


static int test_task_queue_ipc(void)
{
    uint32_t id = 0U, id2 = 0U, rid = 0U;
    uint32_t value = 0U, extra = 0U;
    uint32_t checks = 0U;
    infinos_object_id_t result_object_id;

#define QCHECK(name, op, a, b, status, oi, ov, oe, condition) \
    do { \
        if (!check_worker_queue_request(op, a, b, status, oi, ov, oe) || \
            !(condition)) { \
            microkit_dbg_puts("INFINOS|TASK_QUEUE_TEST: FAIL: " name "\n"); \
            return 0; \
        } \
        checks++; \
        microkit_dbg_puts("INFINOS|TASK_QUEUE_TEST: PASS: " name "\n"); \
    } while (0)

    QCHECK("submit", INFINOS_TASK_OP_SUBMIT,
           INFINOS_TASK_ECHO, 42U, INFINOS_STATUS_OK,
           &id, &value, &extra,
           id != 0U && value == INFINOS_TASK_QUEUED);

    QCHECK("queued status", INFINOS_TASK_OP_STATUS,
           id, 0U, INFINOS_STATUS_OK, &rid, &value, &extra,
           rid == id && value == INFINOS_TASK_QUEUED);

    if (!check_worker_result_request(
            INFINOS_MSG_TASK_QUEUE, id, INFINOS_STATUS_BAD_STATE,
            &rid, &value, &extra) ||
        rid != id || value != INFINOS_TASK_QUEUED) {
        microkit_dbg_puts(
            "INFINOS|TASK_QUEUE_TEST: FAIL: queued result commit rejected\n");
        return 0;
    }
    checks++;
    microkit_dbg_puts(
        "INFINOS|TASK_QUEUE_TEST: PASS: queued result commit rejected\n");

    if (!check_worker_get_result(
            INFINOS_MSG_TASK_QUEUE, id, INFINOS_STATUS_BAD_STATE,
            result_object_id)) {
        microkit_dbg_puts(
            "INFINOS|TASK_QUEUE_TEST: FAIL: queued result not exposed\n");
        return 0;
    }
    checks++;
    microkit_dbg_puts(
        "INFINOS|TASK_QUEUE_TEST: PASS: queued result not exposed\n");

    QCHECK("FIFO dequeue", INFINOS_TASK_OP_DEQUEUE,
           0U, 0U, INFINOS_STATUS_OK, &rid, &value, &extra,
           rid == id && value == INFINOS_TASK_ECHO && extra == 42U);

    QCHECK("running status", INFINOS_TASK_OP_STATUS,
           id, 0U, INFINOS_STATUS_OK, &rid, &value, &extra,
           rid == id && value == INFINOS_TASK_RUNNING);

    if (!check_worker_result_request(
            INFINOS_MSG_TASK_QUEUE, id, INFINOS_STATUS_OK,
            &rid, &value, &extra) ||
        rid != id || value != INFINOS_TASK_COMPLETED) {
        microkit_dbg_puts(
            "INFINOS|TASK_QUEUE_TEST: FAIL: successful result commit\n");
        return 0;
    }
    checks++;
    microkit_dbg_puts(
        "INFINOS|TASK_QUEUE_TEST: PASS: successful result commit\n");

    if (!check_worker_get_result(
            INFINOS_MSG_TASK_QUEUE, id, INFINOS_STATUS_OK,
            result_object_id)) {
        microkit_dbg_puts(
            "INFINOS|TASK_QUEUE_TEST: FAIL: result retrieval\n");
        return 0;
    }
    for (uint32_t i = 0U; i < 32U; i++) {
        uint8_t expected = (uint8_t)(
            published_object_id[i / 8U] >> ((i % 8U) * 8U));
        if (result_object_id[i] != expected) {
            microkit_dbg_puts(
                "INFINOS|TASK_QUEUE_TEST: FAIL: result ID mismatch\n");
            return 0;
        }
    }
    checks++;
    microkit_dbg_puts(
        "INFINOS|TASK_QUEUE_TEST: PASS: result retrieval\n");

    QCHECK("completed status retained", INFINOS_TASK_OP_STATUS,
           id, 0U, INFINOS_STATUS_OK, &rid, &value, &extra,
           rid == id && value == INFINOS_TASK_COMPLETED);

    if (!check_worker_result_request(
            INFINOS_MSG_TASK_QUEUE, id, INFINOS_STATUS_BAD_STATE,
            &rid, &value, &extra) ||
        rid != id || value != INFINOS_TASK_COMPLETED) {
        microkit_dbg_puts(
            "INFINOS|TASK_QUEUE_TEST: FAIL: duplicate result commit rejected\n");
        return 0;
    }
    checks++;
    microkit_dbg_puts(
        "INFINOS|TASK_QUEUE_TEST: PASS: duplicate result commit rejected\n");

    QCHECK("empty queue", INFINOS_TASK_OP_DEQUEUE,
           0U, 0U, INFINOS_STATUS_NOT_FOUND, &rid, &value, &extra,
           1);

    QCHECK("second submit", INFINOS_TASK_OP_SUBMIT,
           INFINOS_TASK_ECHO, 42U, INFINOS_STATUS_OK,
           &id2, &value, &extra,
           id2 != 0U && id2 != id && value == INFINOS_TASK_QUEUED);

    QCHECK("second dequeue", INFINOS_TASK_OP_DEQUEUE,
           0U, 0U, INFINOS_STATUS_OK, &rid, &value, &extra,
           rid == id2 && value == INFINOS_TASK_ECHO && extra == 42U);

    QCHECK("failed completion", INFINOS_TASK_OP_COMPLETE,
           id2, 0U, INFINOS_STATUS_OK, &rid, &value, &extra,
           rid == id2 && value == INFINOS_TASK_FAILED);

    QCHECK("failed status retained", INFINOS_TASK_OP_STATUS,
           id2, 0U, INFINOS_STATUS_OK, &rid, &value, &extra,
           rid == id2 && value == INFINOS_TASK_FAILED);

    QCHECK("unknown request", INFINOS_TASK_OP_STATUS,
           0xFFFFFFFFU, 0U, INFINOS_STATUS_NOT_FOUND,
           &rid, &value, &extra, 1);

#undef QCHECK

    if (checks != 16U) {
        microkit_dbg_puts("INFINOS|TASK_QUEUE_IPC_TEST: FAIL: check count\n");
        return 0;
    }

    microkit_dbg_puts("INFINOS|TASK_QUEUE_IPC_TEST: PASS: 16 checks\n");
    return 1;
}


static int test_task_dag_ipc(void)
{
    uint32_t a_id = 0U, b_id = 0U;
    uint32_t a2_id = 0U, b2_id = 0U;
    uint32_t rid = 0U, value = 0U, extra = 0U;
    uint32_t checks = 0U;

#define DGCHECK(name, op, a, b, c, d, status, oi, ov, oe, condition) \
    do { \
        if (!check_worker_dag_request( \
                op, a, b, c, d, status, oi, ov, oe) || \
            !(condition)) { \
            microkit_dbg_puts( \
                "INFINOS|TASK_DAG_IPC_TEST: FAIL: " name "\n"); \
            return 0; \
        } \
        checks++; \
        microkit_dbg_puts( \
            "INFINOS|TASK_DAG_IPC_TEST: PASS: " name "\n"); \
    } while (0)

    DGCHECK("invalid stage payload",
            INFINOS_DAG_OP_SUBMIT,
            INFINOS_TASK_ECHO, 43U,
            INFINOS_TASK_ECHO, 42U,
            INFINOS_STATUS_INVALID,
            NULL, NULL, NULL, 1);

    DGCHECK("submit two-stage workflow",
            INFINOS_DAG_OP_SUBMIT,
            INFINOS_TASK_ECHO, 42U,
            INFINOS_TASK_ECHO, 42U,
            INFINOS_STATUS_OK,
            &a_id, &b_id, &extra,
            a_id != 0U && b_id > a_id &&
            extra == INFINOS_DAG_ACTIVE);

    DGCHECK("Stage B initially blocked",
            INFINOS_DAG_OP_STATUS,
            b_id, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == b_id && value == INFINOS_TASK_BLOCKED &&
            extra == INFINOS_DAG_ACTIVE);

    DGCHECK("active workflow rejects second submit",
            INFINOS_DAG_OP_SUBMIT,
            INFINOS_TASK_ECHO, 42U,
            INFINOS_TASK_ECHO, 42U,
            INFINOS_STATUS_BAD_STATE,
            NULL, NULL, NULL, 1);

    DGCHECK("dequeue rejects nonzero arguments",
            INFINOS_DAG_OP_DEQUEUE,
            1U, 0U, 0U, 0U,
            INFINOS_STATUS_INVALID,
            NULL, NULL, NULL, 1);

    DGCHECK("dequeue Stage A",
            INFINOS_DAG_OP_DEQUEUE,
            0U, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == a_id && value == INFINOS_TASK_ECHO &&
            extra == 42U);

    DGCHECK("dequeue blocked while Stage A runs",
            INFINOS_DAG_OP_DEQUEUE,
            0U, 0U, 0U, 0U,
            INFINOS_STATUS_BAD_STATE,
            NULL, NULL, &extra,
            extra == INFINOS_DAG_ACTIVE);

    DGCHECK("Stage A running status",
            INFINOS_DAG_OP_STATUS,
            a_id, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == a_id && value == INFINOS_TASK_RUNNING);

    if (!check_worker_result_request(
            INFINOS_MSG_TASK_DAG, a_id, INFINOS_STATUS_OK,
            &rid, &value, &extra) ||
        rid != a_id || value != INFINOS_TASK_COMPLETED ||
        extra != INFINOS_DAG_ACTIVE) {
        microkit_dbg_puts(
            "INFINOS|TASK_DAG_TEST: FAIL: Stage A result commit\n");
        return 0;
    }
    checks++;
    microkit_dbg_puts(
        "INFINOS|TASK_DAG_TEST: PASS: Stage A result commit\n");

    infinos_object_id_t dag_result_id;
    if (!check_worker_get_result(
            INFINOS_MSG_TASK_DAG, a_id, INFINOS_STATUS_OK,
            dag_result_id)) {
        microkit_dbg_puts(
            "INFINOS|TASK_DAG_TEST: FAIL: Stage A result retrieval\n");
        return 0;
    }
    for (uint32_t i = 0U; i < 32U; i++) {
        uint8_t expected = (uint8_t)(
            published_object_id[i / 8U] >> ((i % 8U) * 8U));
        if (dag_result_id[i] != expected) {
            microkit_dbg_puts(
                "INFINOS|TASK_DAG_TEST: FAIL: Stage A result ID mismatch\n");
            return 0;
        }
    }
    checks++;
    microkit_dbg_puts(
        "INFINOS|TASK_DAG_TEST: PASS: Stage A result retrieval\n");

    DGCHECK("Stage B becomes queued",
            INFINOS_DAG_OP_STATUS,
            b_id, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == b_id && value == INFINOS_TASK_QUEUED);

    DGCHECK("dequeue Stage B",
            INFINOS_DAG_OP_DEQUEUE,
            0U, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == b_id && value == INFINOS_TASK_ECHO &&
            extra == 42U);

    if (!check_worker_result_request(
            INFINOS_MSG_TASK_DAG, b_id, INFINOS_STATUS_OK,
            &rid, &value, &extra) ||
        rid != b_id || value != INFINOS_TASK_COMPLETED ||
        extra != INFINOS_DAG_COMPLETED) {
        microkit_dbg_puts(
            "INFINOS|TASK_DAG_TEST: FAIL: Stage B result commit\n");
        return 0;
    }
    checks++;
    microkit_dbg_puts(
        "INFINOS|TASK_DAG_TEST: PASS: Stage B result commit\n");

    DGCHECK("completed workflow status retained",
            INFINOS_DAG_OP_STATUS,
            b_id, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == b_id && value == INFINOS_TASK_COMPLETED &&
            extra == INFINOS_DAG_COMPLETED);

    DGCHECK("completed workflow has no ready task",
            INFINOS_DAG_OP_DEQUEUE,
            0U, 0U, 0U, 0U,
            INFINOS_STATUS_NOT_FOUND,
            NULL, NULL, &extra,
            extra == INFINOS_DAG_COMPLETED);

    DGCHECK("submit next workflow after completion",
            INFINOS_DAG_OP_SUBMIT,
            INFINOS_TASK_ECHO, 42U,
            INFINOS_TASK_ECHO, 42U,
            INFINOS_STATUS_OK,
            &a2_id, &b2_id, &extra,
            a2_id > b_id && b2_id > a2_id &&
            extra == INFINOS_DAG_ACTIVE);

    DGCHECK("dequeue second workflow Stage A",
            INFINOS_DAG_OP_DEQUEUE,
            0U, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == a2_id && value == INFINOS_TASK_ECHO &&
            extra == 42U);

    DGCHECK("Stage A failure propagates",
            INFINOS_DAG_OP_COMPLETE,
            a2_id, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == a2_id && value == INFINOS_TASK_FAILED &&
            extra == INFINOS_DAG_FAILED);

    DGCHECK("Stage B marked failed",
            INFINOS_DAG_OP_STATUS,
            b2_id, 0U, 0U, 0U,
            INFINOS_STATUS_OK,
            &rid, &value, &extra,
            rid == b2_id && value == INFINOS_TASK_FAILED &&
            extra == INFINOS_DAG_FAILED);

    DGCHECK("failed workflow has no ready task",
            INFINOS_DAG_OP_DEQUEUE,
            0U, 0U, 0U, 0U,
            INFINOS_STATUS_NOT_FOUND,
            NULL, NULL, &extra,
            extra == INFINOS_DAG_FAILED);

    DGCHECK("unknown request status",
            INFINOS_DAG_OP_STATUS,
            0xFFFFFFFFU, 0U, 0U, 0U,
            INFINOS_STATUS_NOT_FOUND,
            &rid, NULL, NULL,
            rid == 0xFFFFFFFFU);

#undef DGCHECK

    if (checks != 21U) {
        microkit_dbg_puts(
            "INFINOS|TASK_DAG_IPC_TEST: FAIL: check count\n");
        return 0;
    }

    microkit_dbg_puts(
        "INFINOS|TASK_DAG_IPC_TEST: PASS: 21 checks\n");
    return 1;
}


static int fwcfg_read_item(uint16_t selector, uint8_t *buffer,
                           size_t length)
{
    volatile uint16_t *selector_reg =
        (volatile uint16_t *)(fwcfg_regs + 8U);
    volatile uint8_t *data_reg =
        (volatile uint8_t *)fwcfg_regs;

    uint16_t be_selector =
        (uint16_t)((selector << 8) | (selector >> 8));

    *selector_reg = be_selector;
    __asm__ volatile("dsb sy" ::: "memory");

    for (size_t i = 0; i < length; i++) {
        buffer[i] = data_reg[0];
    }

    return 1;
}

static int fwcfg_probe(void)
{
    uint8_t signature[4];
    uint8_t features[4];

    fwcfg_read_item(0x0000U, signature, sizeof(signature));

    if (signature[0] == 'Q' &&
        signature[1] == 'E' &&
        signature[2] == 'M' &&
        signature[3] == 'U') {
        uart_puts("  [OK] FW_CFG signature: QEMU\r\n");
    } else {
        uart_puts("  [FAIL] FW_CFG signature\r\n");
        return 0;
    }

    fwcfg_read_item(0x0001U, features, sizeof(features));

    if ((features[0] & 0x02U) != 0U) {
        uart_puts("  [OK] FW_CFG DMA available\r\n");
        return 1;
    }
    uart_puts("  [FAIL] FW_CFG DMA unavailable\r\n");
    return 0;
}


#define FWCFG_DMA_BUFFER_OFFSET 0x100U
#define FWCFG_DMA_BUFFER_SIZE   0x1000U
#define FWCFG_FILE_DIR          0x0019U
#define FWCFG_DMA_SELECT        0x08U
#define FWCFG_DMA_READ          0x02U
#define FWCFG_DMA_WRITE         0x10U

static void fwcfg_store_be32(volatile uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static void fwcfg_store_be64(volatile uint8_t *p, uint64_t value)
{
    fwcfg_store_be32(p, (uint32_t)(value >> 32));
    fwcfg_store_be32(p + 4, (uint32_t)value);
}

static uint32_t fwcfg_load_be32(const volatile uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static int fwcfg_dma_transfer(uint16_t selector, uint32_t operation,
                              size_t length)
{
    volatile uint8_t *descriptor =
        (volatile uint8_t *)fwcfg_dma_vaddr;
    if (fwcfg_dma_vaddr == 0U || fwcfg_dma_paddr == 0U ||
        fwcfg_regs == 0U || length == 0U ||
        length > FWCFG_DMA_BUFFER_SIZE) {
        return 0;
    }

    uint32_t control =
        ((uint32_t)selector << 16) |
        FWCFG_DMA_SELECT |
        operation;

    fwcfg_store_be32(descriptor, control);
    fwcfg_store_be32(descriptor + 4, (uint32_t)length);
    fwcfg_store_be64(descriptor + 8,
                     (uint64_t)(fwcfg_dma_paddr +
                                FWCFG_DMA_BUFFER_OFFSET));

    __asm__ volatile("dsb sy" ::: "memory");

    /*
     * FW_CFG DMA address register is big-endian.
     * Write the high half first and the low half last;
     * writing the low half triggers the operation.
     */
    volatile uint32_t *dma_address =
        (volatile uint32_t *)(fwcfg_regs + 16U);

    dma_address[0] = __builtin_bswap32(
        (uint32_t)((uint64_t)fwcfg_dma_paddr >> 32));
    __asm__ volatile("dsb sy" ::: "memory");
    dma_address[1] =
        __builtin_bswap32((uint32_t)fwcfg_dma_paddr);

    __asm__ volatile("dsb sy" ::: "memory");

    for (uint32_t i = 0U; i < 1000000U; i++) {
        uint32_t result = fwcfg_load_be32(descriptor);

        if (result == 0U) {
            __asm__ volatile("dsb sy" ::: "memory");
            return 1;
        }

        if ((result & 0x01U) != 0U) {
            return 0;
        }
    }

    return 0;
}

static int fwcfg_name_is(const volatile uint8_t *name,
                         const char *expected)
{
    size_t i = 0U;

    while (expected[i] != '\0') {
        if (name[i] != (uint8_t)expected[i]) {
            return 0;
        }
        i++;
    }

    return name[i] == 0U;
}



#define RAMFB_WIDTH  1024U
#define RAMFB_HEIGHT 768U

static void ramfb_fill_rect(uint32_t x, uint32_t y,
                            uint32_t width, uint32_t height,
                            uint32_t color)
{
    volatile uint32_t *pixels =
        (volatile uint32_t *)framebuffer_vaddr;

    if (x >= RAMFB_WIDTH || y >= RAMFB_HEIGHT) {
        return;
    }

    if (width > RAMFB_WIDTH - x) {
        width = RAMFB_WIDTH - x;
    }

    if (height > RAMFB_HEIGHT - y) {
        height = RAMFB_HEIGHT - y;
    }

    for (uint32_t row = y; row < y + height; row++) {
        for (uint32_t col = x; col < x + width; col++) {
            pixels[row * RAMFB_WIDTH + col] = color;
        }
    }
}


#define RAMFB_FONT_WIDTH  8U
#define RAMFB_FONT_HEIGHT 8U

#define FB_BG       0x00000000U
#define FB_PANEL    0x001B2A40U
#define FB_WHITE    0x00FFFFFFU
#define FB_MUTED    0x00B0B0B0U
#define FB_GREEN    0x0065DDA5U
#define FB_CYAN     0x0058C8F0U

static void ramfb_draw_char_large(uint32_t x, uint32_t y,
                                  unsigned char ch,
                                  uint32_t foreground,
                                  uint32_t background)
{
    if (x + 16U > RAMFB_WIDTH || y + 16U > RAMFB_HEIGHT)
        return;

    const uint8_t *glyph = infinos_console_font[ch];

    ramfb_fill_rect(x, y, 16U, 16U, background);

    volatile uint32_t *pixels =
        (volatile uint32_t *)framebuffer_vaddr;

    for (uint32_t row = 0U; row < 8U; row++) {
        for (uint32_t col = 0U; col < 8U; col++) {
            uint32_t color =
                (glyph[row] & (uint8_t)(0x80U >> col))
                ? foreground : background;

            for (uint32_t dy = 0U; dy < 2U; dy++) {
                for (uint32_t dx = 0U; dx < 2U; dx++) {
                    pixels[(y + row * 2U + dy) *
                           RAMFB_WIDTH + x + col * 2U + dx] = color;
                }
            }
        }
    }
}

static void console_prompt(void);

static void ramfb_draw_text_large(uint32_t x, uint32_t y,
                                  const char *text,
                                  uint32_t foreground,
                                  uint32_t background)
{
    while (*text != '\0') {
        ramfb_draw_char_large(x, y, (unsigned char)*text,
                              foreground, background);
        x += 16U;
        text++;
    }
}

static void ramfb_console_boot_screen(void)
{
    ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, RAMFB_HEIGHT, FB_BG);
    ramfb_fill_rect(112U, 48U, 800U, 560U, FB_PANEL);

    /* Large block-letter INFINOS wordmark at the top. */
    ramfb_draw_text_large(400U, 100U, "INFINOS",
                          FB_CYAN, FB_PANEL);
    ramfb_draw_text_large(300U, 205U, "SYSTEM STARTUP",
                          FB_WHITE, FB_PANEL);
    ramfb_draw_text_large(260U, 300U, "DISK INITIALIZATION",
                          FB_MUTED, FB_PANEL);

    ramfb_fill_rect(176U, 416U, 672U, 26U, FB_MUTED);
    ramfb_fill_rect(180U, 420U, 664U, 18U, 0x00304050U);

    ramfb_draw_text_large(260U, 520U, "LIVE COMPLETED / TOTAL",
                          FB_MUTED, FB_PANEL);

    __asm__ volatile("dsb sy" ::: "memory");
}


/* Legacy VirtIO-MMIO keyboard transport. */
#define VKBD_BASE_OFFSET       0xE00U
#define VKBD_MAGIC             0x74726976U
#define VKBD_DEVICE_ID         18U
#define VKBD_QUEUE_SIZE        16U
#define VKBD_USED_OFFSET       4096U
#define VKBD_EVENT_OFFSET      4288U

#define VKBD_STATUS_ACK        1U
#define VKBD_STATUS_DRIVER     2U
#define VKBD_STATUS_DRIVER_OK  4U
#define VKBD_STATUS_FEATURES   8U

#define VKBD_EVENT_KEY         1U

struct virtio_kbd_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct virtio_kbd_used_elem {
    uint32_t id;
    uint32_t len;
};

struct virtio_kbd_event {
    uint16_t type;
    uint16_t code;
    uint32_t value;
};

static uint16_t virtio_kbd_last_used;
static uint32_t console_cursor_x = 16U;
static uint32_t console_cursor_y = 16U;
static char console_input[128];
static size_t console_input_length;
static char console_history[16][128];
static size_t console_history_count;
static size_t console_history_position;
static int recovery_prompt_active;
static int recovery_format_allowed;
static int request_infinfs_recovery_format(void);
static int recovery_format_armed;

static int virtio_kbd_ready;

#define CONSOLE_LEFT       16U
#define CONSOLE_LINE       24U
#define CONSOLE_CHAR       16U

static void console_scroll(void)
{
    volatile uint32_t *pixels =
        (volatile uint32_t *)framebuffer_vaddr;

    for (uint32_t y = 0U; y < RAMFB_HEIGHT - CONSOLE_LINE; y++) {
        for (uint32_t x = 0U; x < RAMFB_WIDTH; x++) {
            pixels[y * RAMFB_WIDTH + x] =
                pixels[(y + CONSOLE_LINE) * RAMFB_WIDTH + x];
        }
    }

    ramfb_fill_rect(0U, RAMFB_HEIGHT - CONSOLE_LINE,
                    RAMFB_WIDTH, CONSOLE_LINE, FB_BG);
}

static void console_newline(void)
{
    console_cursor_x = CONSOLE_LEFT;
    console_cursor_y += CONSOLE_LINE;

    if (console_cursor_y + CONSOLE_CHAR > RAMFB_HEIGHT) {
        console_scroll();
        console_cursor_y -= CONSOLE_LINE;
    }
}

static void console_emit_char(unsigned char ch, uint32_t color)
{
    if (ch == '\n') {
        console_newline();
        return;
    }

    if (ch == '\r')
        return;

    if (console_cursor_x + CONSOLE_CHAR > RAMFB_WIDTH)
        console_newline();

    ramfb_draw_char_large(console_cursor_x, console_cursor_y,
                          ch, color, FB_BG);
    console_cursor_x += CONSOLE_CHAR;
}

static void console_write_color(const char *text, uint32_t color)
{
    while (*text != '\0')
        console_emit_char((unsigned char)*text++, color);
}

static void console_write(const char *text)
{
    console_write_color(text, FB_WHITE);
}

static void console_prompt(void)
{
    console_write_color("infinos>", FB_GREEN);
}

static void ramfb_console_ready_screen(void)
{
    ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, RAMFB_HEIGHT, FB_BG);

    console_cursor_x = 16U;
    console_cursor_y = 16U;

    console_write_color("INFINOS\n", FB_CYAN);
    console_write_color("System initialization complete.\n\n",
                        FB_WHITE);
    console_prompt();

    __asm__ volatile("dsb sy" ::: "memory");
}

static void ramfb_recovery_screen(void)
{
    ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, RAMFB_HEIGHT, FB_BG);

    console_cursor_x = 16U;
    console_cursor_y = 16U;

    console_write_color("INFINOS - STORAGE RECOVERY\n", FB_CYAN);
    console_write_color("WARNING: Storage recovery is required.\n",
                        FB_WHITE);
    console_write_color(
        "Recovery startup has not modified the physical disk.\n\n",
        FB_WHITE);

    console_write_color(
        "P - Preserve data and continue with volatile storage\n",
        FB_GREEN);

    if (recovery_format_allowed) {
        console_write_color(
            "W - Start disk recovery (ERASES ALL DISK DATA)\n",
            FB_CYAN);
        console_write_color(
            "\nFormatting requires a second confirmation.\n",
            FB_MUTED);
    } else {
        console_write_color(
            "Disk formatting is unavailable: disk state is not confirmed corrupt.\n",
            FB_MUTED);
        console_write_color(
            "Only preserve mode is available.\n",
            FB_GREEN);
    }

    __asm__ volatile("dsb sy" ::: "memory");
}

static void recovery_preserve_data(void)
{
    if (!recovery_prompt_active) {
        return;
    }

    recovery_prompt_active = 0;
    console_input_length = 0U;
    console_input[0] = '\0';
    uart_input_length = 0U;
    uart_input[0] = '\0';

    microkit_dbg_puts(
        "INFINOS|RECOVERY: PRESERVE_DATA: volatile storage selected\n");
    uart_puts(
        "\r\nPreserving physical disk. Using volatile filesystem only.\r\n");

    ramfb_console_ready_screen();
    uart_puts("infinos> ");
}

static void recovery_handle_key(char key)
{
    if (!recovery_prompt_active || key == '\r' || key == '\n') {
        return;
    }

    if (key == 'p' || key == 'P') {
        recovery_format_armed = 0;
        recovery_preserve_data();
        return;
    }

    if ((key == 'w' || key == 'W') &&
        recovery_format_allowed && !recovery_format_armed) {
        recovery_format_armed = 1;
        console_write_color(
            "\nERASE THE ENTIRE DISK? Press Y to confirm, any other key to cancel.\n",
            FB_CYAN);
        uart_puts(
            "\r\nERASE THE ENTIRE DISK? Press Y to confirm, any other key to cancel.\r\n");
        return;
    }

    if (!recovery_format_armed) {
        return;
    }

    recovery_format_armed = 0;

    if (key != 'y' && key != 'Y') {
        console_write("Formatting cancelled.\n");
        uart_puts("Formatting cancelled.\r\n");
        return;
    }

    console_write("\nFormatting disk...\n");
    uart_puts("\r\nFormatting disk...\r\n");

    if (request_infinfs_recovery_format()) {
        recovery_prompt_active = 0;
        microkit_dbg_puts("INFINOS|RECOVERY: FORMAT: success\n");
        ramfb_console_ready_screen();
        uart_puts("Disk recovery complete.\r\ninfinos> ");
    } else {
        recovery_format_allowed = 0;
        console_write_color(
            "Disk recovery failed. Disk remains in recovery mode.\n",
            FB_CYAN);
        console_write_color(
            "Destructive recovery disabled until restart and status verification.\n",
            FB_MUTED);
        uart_puts(
            "Disk recovery failed. Disk remains in recovery mode.\r\n");
        uart_puts(
            "Destructive recovery disabled until restart and status verification.\r\n");
    }
}

static volatile uint32_t *virtio_kbd_reg(uint32_t offset)
{
    return (volatile uint32_t *)(virtio_keyboard_vaddr +
                                 VKBD_BASE_OFFSET + offset);
}

static void virtio_kbd_barrier(void)
{
    __asm__ volatile("dmb osh" ::: "memory");
}

static void virtio_keyboard_init(void)
{
    volatile uint8_t *queue =
        (volatile uint8_t *)virtio_keyboard_queue_vaddr;

    volatile struct virtio_kbd_desc *desc =
        (volatile struct virtio_kbd_desc *)queue;

    volatile uint16_t *avail_flags =
        (volatile uint16_t *)(queue + VKBD_QUEUE_SIZE * 16U);
    volatile uint16_t *avail_idx = avail_flags + 1;
    volatile uint16_t *avail_ring = avail_idx + 1;

    volatile uint16_t *used_idx =
        (volatile uint16_t *)(queue + VKBD_USED_OFFSET + 2U);

    if (virtio_keyboard_vaddr == 0U ||
        virtio_keyboard_queue_vaddr == 0U ||
        virtio_keyboard_queue_paddr == 0U) {
        uart_puts("INFINOS|VIRTIO_KBD: invalid mapping\r\n");
        return;
    }

    if ((virtio_keyboard_queue_paddr & 0xFFFU) != 0U ||
        (virtio_keyboard_queue_paddr >> 12) > 0xFFFFFFFFU) {
        uart_puts("INFINOS|VIRTIO_KBD: invalid DMA address\r\n");
        return;
    }

    uint32_t magic = *virtio_kbd_reg(0x000U);
    uint32_t version = *virtio_kbd_reg(0x004U);
    uint32_t device = *virtio_kbd_reg(0x008U);

    uart_puts("INFINOS|VIRTIO_KBD: magic=");
    uart_put_u64(magic);
    uart_puts(" version=");
    uart_put_u64(version);
    uart_puts(" device=");
    uart_put_u64(device);
    uart_puts("\r\n");

    if (magic != VKBD_MAGIC || version != 1U ||
        device != VKBD_DEVICE_ID) {
        uart_puts("INFINOS|VIRTIO_KBD: identification failed\r\n");
        return;
    }

    *virtio_kbd_reg(0x070U) = 0U;
    *virtio_kbd_reg(0x070U) = VKBD_STATUS_ACK;
    *virtio_kbd_reg(0x070U) =
        VKBD_STATUS_ACK | VKBD_STATUS_DRIVER;

    *virtio_kbd_reg(0x020U) = 0U;
    *virtio_kbd_reg(0x070U) =
        VKBD_STATUS_ACK | VKBD_STATUS_DRIVER |
        VKBD_STATUS_FEATURES;

    if ((*virtio_kbd_reg(0x070U) & VKBD_STATUS_FEATURES) == 0U) {
        uart_puts("INFINOS|VIRTIO_KBD: features rejected\r\n");
        *virtio_kbd_reg(0x070U) |= 128U;
        return;
    }

    *virtio_kbd_reg(0x030U) = 0U;
    uint32_t queue_max = *virtio_kbd_reg(0x034U);

    uart_puts("INFINOS|VIRTIO_KBD: queue max=");
    uart_put_u64(queue_max);
    uart_puts("\r\n");

    if (queue_max < VKBD_QUEUE_SIZE) {
        uart_puts("INFINOS|VIRTIO_KBD: queue too small\r\n");
        *virtio_kbd_reg(0x070U) |= 128U;
        return;
    }

    for (uint32_t i = 0U; i < 8192U; i++) {
        queue[i] = 0U;
    }

    *virtio_kbd_reg(0x028U) = 4096U;
    *virtio_kbd_reg(0x038U) = VKBD_QUEUE_SIZE;
    *virtio_kbd_reg(0x03CU) = 4096U;

    for (uint32_t i = 0U; i < VKBD_QUEUE_SIZE; i++) {
        desc[i].addr = virtio_keyboard_queue_paddr +
                       VKBD_EVENT_OFFSET + (uint64_t)i * 8U;
        desc[i].len = sizeof(struct virtio_kbd_event);
        desc[i].flags = 2U;
        desc[i].next = 0U;
        avail_ring[i] = (uint16_t)i;
    }

    *avail_flags = 0U;
    *avail_idx = VKBD_QUEUE_SIZE;
    *used_idx = 0U;
    virtio_kbd_last_used = 0U;

    virtio_kbd_barrier();

    *virtio_kbd_reg(0x040U) =
        (uint32_t)(virtio_keyboard_queue_paddr >> 12);

    *virtio_kbd_reg(0x070U) =
        VKBD_STATUS_ACK | VKBD_STATUS_DRIVER |
        VKBD_STATUS_FEATURES | VKBD_STATUS_DRIVER_OK;

    if ((*virtio_kbd_reg(0x070U) & VKBD_STATUS_DRIVER_OK) == 0U) {
        uart_puts("INFINOS|VIRTIO_KBD: DRIVER_OK failed\r\n");
        return;
    }

    virtio_kbd_ready = 1;
    virtio_kbd_barrier();
    *virtio_kbd_reg(0x050U) = 0U;

    uart_puts("INFINOS|VIRTIO_KBD: initialized\r\n");
}



static void console_input_clear_display(void)
{
    while (console_input_length > 0U) {
        console_input_length--;

        if (console_cursor_x > CONSOLE_LEFT) {
            console_cursor_x -= CONSOLE_CHAR;
        } else if (console_cursor_y > 16U) {
            console_cursor_y -= CONSOLE_LINE;
            console_cursor_x = RAMFB_WIDTH - CONSOLE_CHAR;
        }

        ramfb_draw_char_large(console_cursor_x, console_cursor_y,
                              ' ', FB_WHITE, FB_BG);
    }

    console_input[0] = 0;
}

static void console_history_add(void)
{
    if (console_input_length == 0U)
        return;

    if (console_history_count > 0U) {
        size_t last = console_history_count - 1U;
        size_t i = 0U;

        while (i < sizeof(console_input) &&
               console_history[last][i] == console_input[i] &&
               console_input[i] != 0)
            i++;

        if (i == console_input_length &&
            console_history[last][i] == 0) {
            console_history_position = console_history_count;
            return;
        }
    }

    if (console_history_count == 16U) {
        for (size_t i = 1U; i < 16U; i++) {
            for (size_t j = 0U; j < sizeof(console_input); j++)
                console_history[i - 1U][j] = console_history[i][j];
        }
        console_history_count--;
    }

    for (size_t i = 0U; i <= console_input_length; i++)
        console_history[console_history_count][i] = console_input[i];

    console_history_count++;
    console_history_position = console_history_count;
}

static void console_history_load(size_t position)
{
    console_input_clear_display();

    if (position >= console_history_count)
        return;

    size_t i = 0U;
    while (i < sizeof(console_input) - 1U &&
           console_history[position][i] != 0) {
        console_input[i] = console_history[position][i];
        i++;
    }

    console_input[i] = 0;
    console_input_length = i;

    for (size_t j = 0U; j < i; j++)
        console_emit_char((unsigned char)console_input[j], FB_WHITE);
}

static int console_left_shift;
static int console_left_ctrl;
static int console_right_ctrl;
static int console_right_shift;
static int console_caps;


static void command_puts(int graphical, const char *text)
{
    if (graphical)
        console_write(text);
    else
        uart_puts(text);
}

static void command_putc(int graphical, char c)
{
    if (graphical)
        console_emit_char((unsigned char)c, FB_WHITE);
    else
        uart_putc(c);
}

static void command_put_u64(int graphical, uint64_t value)
{
    char digits[20];
    size_t n = 0U;

    do {
        digits[n++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value != 0U);

    while (n > 0U)
        command_putc(graphical, digits[--n]);
}

static int command_matches(const char *input, const char *name)
{
    size_t i = 0U;

    while (input[i] != 0 && name[i] != 0) {
        if (input[i] != name[i])
            return 0;
        i++;
    }

    return input[i] == 0 && name[i] == 0;
}


static int infinfs_path_request(uint32_t operation, const char *path);

static int command_fs_list(const char *path, int graphical)
{
    size_t length = 0U;

    while (path[length] != '\0')
        length++;

    if (length == 0U || length >= INFINFS_PATH_MAX) {
        command_puts(graphical, "ls: invalid path\n");
        return 1;
    }

    for (size_t i = 0U; i < length; i++)
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_LIST);
    microkit_mr_set(2, length);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_PATH_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != INFINFS_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK) {
        command_puts(graphical, "ls: unable to list directory\n");
        return 1;
    }

    size_t count = (size_t)microkit_mr_get(1);
    if (count > INFINFS_MAX_ENTRIES) {
        command_puts(graphical, "ls: invalid entry count\n");
        return 1;
    }

    const infinfs_entry_t *entries =
        (const infinfs_entry_t *)(const void *)FILESYSTEM_CONTROL_STAGING;

    if (count == 0U) {
        command_puts(graphical, "(empty)\n");
        return 1;
    }

    for (size_t i = 0U; i < count; i++) {
        command_puts(graphical,
            entries[i].type == INFINFS_DIRECTORY ? "DIR  " : "FILE ");
        command_puts(graphical, entries[i].name);

        if (entries[i].type == INFINFS_FILE) {
            command_puts(graphical, "  ");
            command_put_u64(graphical, entries[i].size);
            command_puts(graphical, " bytes");
        }

        command_puts(graphical, "\n");
    }

    return 1;
}

static int command_fs_path_operation(
    const char *name, uint32_t operation,
    const char *path, int graphical)
{
    if (!infinfs_path_request(operation, path)) {
        command_puts(graphical, name);
        command_puts(graphical, ": filesystem request failed\n");
        return 1;
    }

    command_puts(graphical, name);
    command_puts(graphical, ": OK\n");
    return 1;
}


static int command_fs_write_buffer(
    size_t path_length, size_t data_length, int graphical)
{
    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_WRITE);
    microkit_mr_set(2, path_length);
    microkit_mr_set(3, data_length);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_WRITE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != INFINFS_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK ||
        microkit_mr_get(1) != data_length) {
        command_puts(graphical, "write: filesystem write failed\n");
        return 1;
    }

    command_puts(graphical, "write: OK (");
    command_put_u64(graphical, data_length);
    command_puts(graphical, " bytes)\n");
    return 1;
}

static int command_fs_cat(const char *path, int graphical)
{
    size_t path_length = 0U;

    while (path[path_length] != '\0')
        path_length++;

    if (path_length == 0U || path_length >= INFINFS_PATH_MAX) {
        command_puts(graphical, "cat: invalid path\n");
        return 1;
    }

    /* LOOKUP obtains the current size and exact object identity. */
    for (size_t i = 0; i < path_length; i++)
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_LOOKUP);
    microkit_mr_set(2, path_length);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_PATH_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINFS_LOOKUP_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK) {
        command_puts(graphical, "cat: file lookup failed\n");
        return 1;
    }

    size_t file_size = (size_t)microkit_mr_get(1);

    if (file_size > INFINFS_MAX_FILE_SIZE ||
        file_size > INFINFS_CONTROL_STAGING_SIZE) {
        command_puts(graphical, "cat: invalid file size\n");
        return 1;
    }

    uint64_t object_words[INFINFS_OBJECT_ID_WORDS];
    uint8_t object_id[32];

    for (size_t i = 0; i < INFINFS_OBJECT_ID_WORDS; i++) {
        object_words[i] = microkit_mr_get((seL4_Uint8)(i + 2U));

        for (size_t j = 0; j < 8U; j++) {
            object_id[i * 8U + j] =
                (uint8_t)(object_words[i] >> (j * 8U));
        }
    }

    /* Preserve the Monitor authorization requirement for READ. */
    uint64_t lease_id = 0U;

    if (!monitor_authorize_object(
            object_id, INFINOS_MONITOR_MAX_LEASE_TICKS, &lease_id)) {
        command_puts(graphical, "cat: Monitor authorization denied\n");
        return 1;
    }

    /* READ requires a NUL-terminated path in the staging buffer. */
    for (size_t i = 0; i < path_length; i++)
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];

    FILESYSTEM_CONTROL_STAGING[path_length] = '\0';

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_READ);
    microkit_mr_set(2, lease_id);

    for (size_t i = 0; i < INFINFS_OBJECT_ID_WORDS; i++)
        microkit_mr_set((seL4_Uint8)(i + 3U), object_words[i]);

    response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_READ_REQUEST_WORDS));

    uint32_t read_status =
        (microkit_msginfo_get_label(response) == 0 &&
         microkit_msginfo_get_count(response) == INFINFS_RESPONSE_WORDS &&
         microkit_mr_get(0) == INFINFS_STATUS_OK &&
         microkit_mr_get(1) == file_size);

    /* Release the authorization regardless of the READ result. */
    uint32_t revoke_status =
        monitor_revoke_raw(lease_id, object_words);

    if (!read_status) {
        command_puts(graphical, "cat: authorized read failed\n");
        return 1;
    }

    if (revoke_status != INFINOS_MONITOR_STATUS_OK) {
        command_puts(graphical, "cat: Monitor lease cleanup failed\n");
        return 1;
    }

    /* Print exactly the returned bytes; file data need not be NUL-terminated. */
    for (size_t i = 0; i < file_size; i++)
        command_putc(graphical, (char)FILESYSTEM_CONTROL_STAGING[i]);

    if (file_size == 0U ||
        FILESYSTEM_CONTROL_STAGING[file_size - 1U] != '\n')
        command_putc(graphical, '\n');

    return 1;
}



static void editor_fb_text(uint32_t x, uint32_t y,
                           const char *text, uint32_t foreground,
                           uint32_t background)
{
    while (*text != '\0' && x + 16U <= RAMFB_WIDTH) {
        ramfb_draw_char_large(x, y, (unsigned char)*text,
                              foreground, background);
        x += 16U;
        text++;
    }
}

static void editor_redraw(void)
{
    if (editor.graphical) {
        const uint32_t columns = 62U;
        const uint32_t line_height = 24U;
        size_t row = 0U;
        size_t col = 0U;

        ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, RAMFB_HEIGHT, FB_BG);
        ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, 48U, FB_PANEL);
        ramfb_fill_rect(0U, 704U, RAMFB_WIDTH, 64U, FB_PANEL);

        editor_fb_text(16U, 16U, "INFINOS EDITOR", FB_CYAN, FB_PANEL);
        editor_fb_text(240U, 16U, editor.path, FB_WHITE, FB_PANEL);
        editor_fb_text(800U, 16U,
                       editor.modified ? "[+]" : "[saved]",
                       editor.modified ? FB_GREEN : FB_MUTED,
                       FB_PANEL);

        for (size_t i = 0U; i <= editor.length; i++) {
            int at_cursor = (i == editor.cursor);
            char c = (i < editor.length) ? editor.text[i] : ' ';

            if (at_cursor) {
                ramfb_draw_char_large(16U + (uint32_t)col * 16U,
                                      64U + (uint32_t)row * line_height,
                                      (unsigned char)c, FB_BG, FB_CYAN);
            } else if (i < editor.length && c != '\n') {
                if (row < 26U) {
                    ramfb_draw_char_large(
                        16U + (uint32_t)col * 16U,
                        64U + (uint32_t)row * line_height,
                        (unsigned char)c, FB_WHITE, FB_BG);
                }
            }

            if (i == editor.length)
                break;

            if (c == '\n') {
                row++;
                col = 0U;
            } else {
                col++;
                if (col >= columns) {
                    row++;
                    col = 0U;
                }
            }
        }

        editor_fb_text(16U, 720U,
                       "Ctrl+O: Save       Ctrl+X: Exit",
                       FB_WHITE, FB_PANEL);
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }

    size_t row = 1U;
    size_t col = 1U;

    uart_puts("\033[2J\033[H");
    uart_puts(" INFINOS EDITOR | ");
    uart_puts(editor.path);
    uart_puts(editor.modified ? " [+]\r\n" : " [saved]\r\n");
    uart_puts("----------------------------------------\r\n");

    for (size_t i = 0U; i < editor.length; i++) {
        char c = editor.text[i];

        if (i == editor.cursor) {
            /* Cursor is positioned after rendering below. */
        }

        uart_putc(c);

        if (c == '\n') {
            row++;
            col = 1U;
        } else {
            col++;
        }
    }

    if (editor.cursor == editor.length) {
        /* Cursor at end of file. */
    } else {
        row = 1U;
        col = 1U;
        for (size_t i = 0U; i < editor.cursor; i++) {
            if (editor.text[i] == '\n') {
                row++;
                col = 1U;
            } else {
                col++;
            }
        }
    }

    uart_puts("\r\n\n----------------------------------------\r\n");
    uart_puts("Enter: newline  Backspace: delete  Arrows: move\r\n");
    uart_puts("Ctrl+O: save     Ctrl+X: exit\r\n");

    uart_puts("\033[");
    uart_put_u64(row + 2U);
    uart_putc(';');
    uart_put_u64(col);
    uart_putc('H');
}

static int editor_save(void)
{
    uart_puts("INFINOS|SAVE_TRACE: EDITOR_SAVE_ENTERED\r\n");

    size_t path_length = 0U;

    while (editor.path[path_length] != '\0')
        path_length++;

    if (path_length == 0U ||
        path_length >= INFINFS_PATH_MAX ||
        editor.length > INFINFS_CONTROL_STAGING_SIZE - path_length) {
        if (!editor.graphical)
            uart_puts("\r\nEditor: file too large to save\r\n");
        return 0;
    }

    for (size_t i = 0U; i < path_length; i++)
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)editor.path[i];

    for (size_t i = 0U; i < editor.length; i++)
        FILESYSTEM_CONTROL_STAGING[path_length + i] =
            (uint8_t)editor.text[i];

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_WRITE);
    microkit_mr_set(2, path_length);
    microkit_mr_set(3, editor.length);

    uint64_t save_start;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(save_start));

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_WRITE_REQUEST_WORDS));

    uint64_t save_end;
    uint64_t save_frequency;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(save_end));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(save_frequency));

    uint64_t save_elapsed_ms = save_frequency == 0U
        ? 0U
        : ((save_end - save_start) * 1000ULL) / save_frequency;

    uart_puts("INFINOS|SAVE_TRACE: IPC_RETURNED elapsed_ms=");
    uart_put_u64(save_elapsed_ms);
    uart_puts("\r\n");


    uint32_t save_status = (uint32_t)microkit_mr_get(0);
    uint32_t save_length = (uint32_t)microkit_mr_get(1);
    uint32_t save_label = microkit_msginfo_get_label(response);
    uint32_t save_count = microkit_msginfo_get_count(response);

    if (save_label != 0U ||
        save_count != INFINFS_RESPONSE_WORDS ||
        save_status != INFINFS_STATUS_OK ||
        save_length != editor.length) {
        uart_puts("\r\nEDITOR SAVE DEBUG: label=");
        uart_put_u64(save_label);
        uart_puts(" count=");
        uart_put_u64(save_count);
        uart_puts(" status=");
        uart_put_u64(save_status);
        uart_puts(" length=");
        uart_put_u64(save_length);
        uart_puts(" expected=");
        uart_put_u64((uint32_t)editor.length);
        uart_puts("\r\n");
        uart_puts("EDITOR SAVE: filesystem returned status=");
        uart_put_u64(save_status);
        uart_puts("\r\n");
        return 0;
    }

    /* Retrieve timing breakdown from the filesystem server. */
    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_PERF_STATUS);

    microkit_msginfo perf_response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_INIT_REQUEST_WORDS));

    uint32_t perf_status = (uint32_t)microkit_mr_get(0);
    uint32_t object_ms = (uint32_t)microkit_mr_get(1);
    uint32_t snapshot_ms = (uint32_t)microkit_mr_get(2);
    uint32_t commit_ms = (uint32_t)microkit_mr_get(3);
    uint32_t gc_ms = (uint32_t)microkit_mr_get(4);
    uint32_t gc_verify_ms = (uint32_t)microkit_mr_get(5);
    uint32_t gc_scan_remove_ms = (uint32_t)microkit_mr_get(6);

    if (microkit_msginfo_get_label(perf_response) == 0U &&
        microkit_msginfo_get_count(perf_response) ==
            INFINFS_PERF_RESPONSE_WORDS &&
        perf_status == INFINFS_STATUS_OK) {
        uart_puts("INFINOS|SAVE_PERF: object_ms=");
        uart_put_u64(object_ms);
        uart_puts(" snapshot_ms=");
        uart_put_u64(snapshot_ms);
        uart_puts(" commit_ms=");
        uart_put_u64(commit_ms);
        uart_puts(" gc_ms=");
        uart_put_u64(gc_ms);
        uart_puts(" gc_verify_ms=");
        uart_put_u64(gc_verify_ms);
        uart_puts(" gc_scan_remove_ms=");
        uart_put_u64(gc_scan_remove_ms);
        uart_puts("\r\n");
    } else {
        uart_puts("INFINOS|SAVE_PERF: timing query failed\r\n");
    }

    editor.modified = 0;
    editor.exit_armed = 0;
    if (!editor.graphical)
        uart_puts("\r\nEditor: saved\r\n");
    return 1;
}

static int editor_insert_char(char c)
{
    if (editor.length >= EDITOR_BUFFER_SIZE)
        return 0;

    for (size_t i = editor.length; i > editor.cursor; i--)
        editor.text[i] = editor.text[i - 1U];

    editor.text[editor.cursor++] = c;
    editor.length++;
    editor.modified = 1;
    editor.exit_armed = 0;
    return 1;
}

static void editor_handle_key(char c)
{
    if (c == '\n' && editor.swallow_lf) {
        editor.swallow_lf = 0;
        return;
    }
    editor.swallow_lf = (c == '\r');

    if (editor.escape_state == 1U) {
        editor.escape_state = (c == '[') ? 2U : 0U;
        return;
    }

    if (editor.escape_state == 2U) {
        editor.escape_state = 0U;
    editor.swallow_lf = 0;

        if (c == 'D' && editor.cursor > 0U)
            editor.cursor--;
        else if (c == 'C' && editor.cursor < editor.length)
            editor.cursor++;
        else if (c == 'A' || c == 'B') {
            size_t column = 0U;
            size_t start = editor.cursor;

            while (start > 0U && editor.text[start - 1U] != '\n') {
                start--;
                column++;
            }

            if (c == 'A' && start > 0U) {
                size_t previous = start - 1U;
                while (previous > 0U &&
                       editor.text[previous - 1U] != '\n')
                    previous--;

                size_t previous_length = start - previous - 1U;
                editor.cursor = previous +
                    (column < previous_length ? column : previous_length);
            } else if (c == 'B') {
                size_t next = editor.cursor;
                while (next < editor.length &&
                       editor.text[next] != '\n')
                    next++;

                if (next < editor.length) {
                    next++;
                    size_t next_end = next;
                    while (next_end < editor.length &&
                           editor.text[next_end] != '\n')
                        next_end++;

                    size_t next_length = next_end - next;
                    editor.cursor = next +
                        (column < next_length ? column : next_length);
                }
            }
        }

        editor_redraw();
        return;
    }

    if ((unsigned char)c == 27U) {
        editor.escape_state = 1U;
        return;
    }

    if (c == 15) { /* Ctrl+O */
        (void)editor_save();
        editor_redraw();
        return;
    }

    if (c == 24) { /* Ctrl+X */
        if (editor.modified && !editor.exit_armed) {
            if (!editor.graphical)
                uart_puts("\r\nUnsaved changes! Ctrl+X again to discard.\r\n");
            editor.exit_armed = 1;
            editor_redraw();
            return;
        }

        editor.active = 0;
        if (editor.graphical) {
            editor.graphical = 0;
            console_cursor_x = 16U;
            console_cursor_y = 16U;
            ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, RAMFB_HEIGHT, FB_BG);
            console_prompt();
        } else {
            uart_puts("\033[2J\033[HEditor closed.\r\ninfinos> ");
        }
        return;
    }

    if (c == 8 || c == 127) {
        if (editor.cursor > 0U) {
            for (size_t i = editor.cursor - 1U;
                 i + 1U < editor.length; i++)
                editor.text[i] = editor.text[i + 1U];

            editor.cursor--;
            editor.length--;
            editor.modified = 1;
            editor.exit_armed = 0;
        }
    } else if (c == '\t') {
        for (size_t i = 0U; i < 4U; i++) {
            if (!editor_insert_char(' '))
                break;
        }
    } else if (c == '\r' || c == '\n') {
        size_t line_start = editor.cursor;
        while (line_start > 0U &&
               editor.text[line_start - 1U] != '\n')
            line_start--;

        size_t indent_end = line_start;
        while (indent_end < editor.cursor &&
               (editor.text[indent_end] == ' ' ||
                editor.text[indent_end] == '\t'))
            indent_end++;

        size_t base_indent = indent_end - line_start;

        size_t previous = editor.cursor;
        while (previous > line_start &&
               (editor.text[previous - 1U] == ' ' ||
                editor.text[previous - 1U] == '\t'))
            previous--;

        int after_open_brace =
            previous > line_start &&
            editor.text[previous - 1U] == '{';

        size_t next = editor.cursor;
        while (next < editor.length &&
               (editor.text[next] == ' ' ||
                editor.text[next] == '\t'))
            next++;

        int before_close_brace =
            next < editor.length && editor.text[next] == '}';

        size_t indent = base_indent;
        if (after_open_brace)
            indent += 4U;
        if (before_close_brace && indent >= 4U)
            indent -= 4U;

        if (editor_insert_char('\n')) {
            for (size_t i = 0U; i < indent; i++) {
                if (!editor_insert_char(' '))
                    break;
            }

            /* Between an empty brace pair, create the closing line too. */
            if (after_open_brace && before_close_brace) {
                if (editor_insert_char('\n')) {
                    for (size_t i = 0U; i < base_indent; i++) {
                        if (!editor_insert_char(' '))
                            break;
                    }
                }
                editor.cursor -= base_indent + 1U;
            }
        }
    } else if (c == '}' && editor.length < EDITOR_BUFFER_SIZE) {
        size_t line_start = editor.cursor;
        while (line_start > 0U &&
               editor.text[line_start - 1U] != '\n')
            line_start--;

        size_t whitespace = 0U;
        size_t scan = editor.cursor;
        while (scan > line_start &&
               (editor.text[scan - 1U] == ' ' ||
                editor.text[scan - 1U] == '\t')) {
            scan--;
            whitespace++;
        }

        if (scan == line_start && whitespace > 0U) {
            size_t remove = whitespace < 4U ? whitespace : 4U;

            for (size_t i = 0U; i < remove; i++) {
                for (size_t j = editor.cursor - 1U;
                     j + 1U < editor.length; j++)
                    editor.text[j] = editor.text[j + 1U];

                editor.cursor--;
                editor.length--;
            }
            editor.modified = 1;
            editor.exit_armed = 0;
        }

        (void)editor_insert_char('}');
    } else if (c >= 32 && c <= 126) {
        (void)editor_insert_char(c);
    }

    editor_redraw();
}

static int editor_open(const char *path, int graphical)
{
    size_t path_length = 0U;
    while (path[path_length] != '\0')
        path_length++;

    if (path_length == 0U || path_length >= INFINFS_PATH_MAX) {
        command_puts(graphical, "edit: invalid path\n");
        return 1;
    }

    for (size_t i = 0U; i < path_length; i++)
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_LOOKUP);
    microkit_mr_set(2, path_length);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_PATH_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINFS_LOOKUP_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK) {
        command_puts(graphical, "edit: file not found; use touch first\n");
        return 1;
    }

    size_t file_size = (size_t)microkit_mr_get(1);
    if (file_size > EDITOR_BUFFER_SIZE ||
        file_size > INFINFS_CONTROL_STAGING_SIZE) {
        command_puts(graphical, "edit: file exceeds editor capacity\n");
        return 1;
    }

    uint64_t object_words[INFINFS_OBJECT_ID_WORDS];
    uint8_t object_id[32];

    for (size_t i = 0U; i < INFINFS_OBJECT_ID_WORDS; i++) {
        object_words[i] = microkit_mr_get((seL4_Uint8)(i + 2U));
        for (size_t j = 0U; j < 8U; j++)
            object_id[i * 8U + j] =
                (uint8_t)(object_words[i] >> (j * 8U));
    }

    uint64_t lease_id = 0U;
    if (file_size != 0U &&
        !monitor_authorize_object(
            object_id, INFINOS_MONITOR_MAX_LEASE_TICKS, &lease_id)) {
        command_puts(graphical, "edit: Monitor authorization denied\n");
        return 1;
    }

    for (size_t i = 0U; i < path_length; i++)
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];
    FILESYSTEM_CONTROL_STAGING[path_length] = '\0';

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_READ);
    microkit_mr_set(2, lease_id);
    for (size_t i = 0U; i < INFINFS_OBJECT_ID_WORDS; i++)
        microkit_mr_set((seL4_Uint8)(i + 3U), object_words[i]);

    response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_READ_REQUEST_WORDS));

    int read_ok =
        microkit_msginfo_get_label(response) == 0 &&
        microkit_msginfo_get_count(response) == INFINFS_RESPONSE_WORDS &&
        microkit_mr_get(0) == INFINFS_STATUS_OK &&
        microkit_mr_get(1) == file_size;

    uint32_t revoke_status = INFINOS_MONITOR_STATUS_OK;
    if (lease_id != 0U) {
        revoke_status = monitor_revoke_raw(lease_id, object_words);
    }

    if (!read_ok || revoke_status != INFINOS_MONITOR_STATUS_OK) {
        command_puts(graphical, "edit: authorized read or lease cleanup failed\n");
        return 1;
    }

    for (size_t i = 0U; i < file_size; i++)
        editor.text[i] = (char)FILESYSTEM_CONTROL_STAGING[i];

    for (size_t i = 0U; i < path_length; i++)
        editor.path[i] = path[i];
    editor.path[path_length] = '\0';

    editor.length = file_size;
    editor.cursor = 0U;
    editor.modified = 0;
    editor.exit_armed = 0;
    editor.escape_state = 0U;
    editor.graphical = (graphical != 0);
    editor.active = 1;

    editor_redraw();
    return 1;
}

static int command_fs_run(const char *path, int graphical)
{
    size_t path_length = 0U;

    while (path[path_length] != '\0')
        path_length++;

    if (path_length == 0U || path_length >= INFINFS_PATH_MAX) {
        command_puts(graphical, "run: invalid path\n");
        return 1;
    }

    if (wasm_staging_busy) {
        command_puts(graphical, "run: WASM staging is busy\n");
        return 1;
    }

    for (size_t i = 0; i < path_length; i++)
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_LOOKUP);
    microkit_mr_set(2, path_length);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_PATH_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINFS_LOOKUP_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK) {
        command_puts(graphical, "run: file lookup failed\n");
        return 1;
    }

    size_t file_size = (size_t)microkit_mr_get(1);

    if (file_size < 4U ||
        file_size > INFINOS_WASM_MODULE_MAX_SIZE ||
        file_size > INFINFS_MAX_FILE_SIZE) {
        command_puts(graphical, "run: invalid WASM module size\n");
        return 1;
    }

    uint64_t object_words[INFINFS_OBJECT_ID_WORDS];
    uint8_t object_id[32];

    for (size_t i = 0; i < INFINFS_OBJECT_ID_WORDS; i++) {
        object_words[i] = microkit_mr_get((seL4_Uint8)(i + 2U));

        for (size_t j = 0; j < 8U; j++) {
            object_id[i * 8U + j] =
                (uint8_t)(object_words[i] >> (j * 8U));
        }
    }

    uint64_t lease_id = 0U;

    if (!monitor_authorize_object(
            object_id, INFINOS_MONITOR_MAX_LEASE_TICKS, &lease_id)) {
        command_puts(graphical, "run: Monitor authorization denied\n");
        return 1;
    }

    for (size_t i = 0; i < path_length; i++)
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];

    FILESYSTEM_CONTROL_STAGING[path_length] = '\0';

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_READ);
    microkit_mr_set(2, lease_id);

    for (size_t i = 0; i < INFINFS_OBJECT_ID_WORDS; i++)
        microkit_mr_set((seL4_Uint8)(i + 3U), object_words[i]);

    response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_READ_REQUEST_WORDS));

    uint32_t read_status =
        (microkit_msginfo_get_label(response) == 0 &&
         microkit_msginfo_get_count(response) == INFINFS_RESPONSE_WORDS &&
         microkit_mr_get(0) == INFINFS_STATUS_OK &&
         microkit_mr_get(1) == file_size);

    uint32_t revoke_status =
        monitor_revoke_raw(lease_id, object_words);

    if (!read_status) {
        command_puts(graphical, "run: authorized read failed\n");
        return 1;
    }

    if (revoke_status != INFINOS_MONITOR_STATUS_OK) {
        command_puts(graphical, "run: Monitor lease cleanup failed\n");
        return 1;
    }

    for (size_t i = 0; i < file_size; i++)
        WASM_CONTROL_STAGING[i] = FILESYSTEM_CONTROL_STAGING[i];

    volatile uint32_t *size_ptr =
        (volatile uint32_t *)(uintptr_t)(
            INFINOS_WASM_CONTROL_STAGING_ADDRESS +
            INFINOS_WASM_MODULE_SIZE_OFFSET);

    *size_ptr = (uint32_t)file_size;

    __asm__ volatile("dmb sy" ::: "memory");

    wasm_staging_busy = 1;
    microkit_notify(INFINOS_WASM_CONTROL_NOTIFY_CHANNEL);

    command_puts(graphical, "run: WASM module submitted\n");
    return 1;
}

static int command_filesystem_dispatch(
    const char *input, int graphical)
{
    char command[16];
    char path[INFINFS_PATH_MAX];
    const char *cursor = input;
    size_t command_length = 0U;

    while (*cursor == ' ' || *cursor == '\t')
        cursor++;

    while (cursor[command_length] != '\0' &&
           cursor[command_length] != ' ' &&
           cursor[command_length] != '\t') {
        if (command_length + 1U >= sizeof(command))
            return 0;
        command[command_length] = cursor[command_length];
        command_length++;
    }

    if (command_length == 0U)
        return 0;

    command[command_length] = '\0';
    cursor += command_length;

    int is_ls = command_matches(command, "ls");
    int is_mkdir = command_matches(command, "mkdir");
    int is_rmdir = command_matches(command, "rmdir");
    int is_touch = command_matches(command, "touch");
    int is_rm = command_matches(command, "rm");
    int is_write = command_matches(command, "write");
    int is_upload = command_matches(command, "upload");
    int is_cat = command_matches(command, "cat");
    int is_run = command_matches(command, "run");
    int is_edit = command_matches(command, "edit");

    if (!is_ls && !is_mkdir && !is_rmdir && !is_touch &&
        !is_rm && !is_write && !is_upload && !is_cat && !is_run &&
        !is_edit)
        return 0;

    while (*cursor == ' ' || *cursor == '\t')
        cursor++;

    if (is_ls && *cursor == '\0')
        return command_fs_list("/", graphical);

    size_t path_length = 0U;
    while (cursor[path_length] != '\0' &&
           cursor[path_length] != ' ' &&
           cursor[path_length] != '\t') {
        if (path_length + 1U >= sizeof(path)) {
            command_puts(graphical, "Path too long\n");
            return 1;
        }
        path[path_length] = cursor[path_length];
        path_length++;
    }

    if (path_length == 0U) {
        command_puts(graphical, "Usage: ");
        command_puts(graphical, command);
        command_puts(graphical, is_ls ? " [path]\n" : " /path\n");
        return 1;
    }

    path[path_length] = '\0';
    cursor += path_length;

    while (*cursor == ' ' || *cursor == '\t')
        cursor++;

    if (is_upload) {
        if (graphical) {
            command_puts(graphical,
                "upload: UART console only\n");
            return 1;
        }

        if (*cursor < '0' || *cursor > '9') {
            command_puts(graphical,
                "Usage: upload /path SIZE\n");
            return 1;
        }

        size_t upload_size = 0U;

        while (*cursor >= '0' && *cursor <= '9') {
            size_t digit = (size_t)(*cursor - '0');

            if (upload_size >
                (INFINFS_MAX_FILE_SIZE - digit) / 10U) {
                command_puts(graphical,
                    "upload: maximum size is 4096 bytes\n");
                return 1;
            }

            upload_size = upload_size * 10U + digit;
            cursor++;
        }

        while (*cursor == ' ' || *cursor == '\t')
            cursor++;

        if (*cursor != '\0' || upload_size == 0U ||
            upload_size > INFINFS_CONTROL_STAGING_SIZE - path_length) {
            command_puts(graphical,
                "upload: invalid size or arguments\n");
            return 1;
        }

        for (size_t i = 0U; i < path_length; i++)
            FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];

        uart_upload_path_length = path_length;
        uart_upload_size = upload_size;
        uart_upload_received = 0U;
        uart_upload_active = 1;

        command_puts(graphical, "UPLOAD READY\n");
        return 1;
    }

    if (is_write) {
        if (*cursor != '"') {
            command_puts(graphical,
                "Usage: write /path \"text\"\n");
            return 1;
        }

        /* Keep the path at the start and append payload after it. */
        for (size_t i = 0; i < path_length; i++)
            FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];

        cursor++;
        size_t data_length = 0U;

        while (*cursor != '\0' && *cursor != '"') {
            if (data_length >= INFINFS_MAX_FILE_SIZE ||
                data_length >= INFINFS_CONTROL_STAGING_SIZE - path_length) {
                command_puts(graphical, "write: content too large\n");
                return 1;
            }

            FILESYSTEM_CONTROL_STAGING[path_length + data_length] =
                (uint8_t)*cursor;
            data_length++;
            cursor++;
        }

        if (*cursor != '"') {
            command_puts(graphical, "write: missing closing quote\n");
            return 1;
        }

        cursor++;

        while (*cursor == ' ' || *cursor == '\t')
            cursor++;

        if (*cursor != '\0') {
            command_puts(graphical, "write: unexpected trailing text\n");
            return 1;
        }

        return command_fs_write_buffer(
            path_length, data_length, graphical);
    }

    if (*cursor != '\0') {
        command_puts(graphical, "Too many arguments\n");
        return 1;
    }

    if (is_edit)
        return editor_open(path, graphical);

    if (is_run)
        return command_fs_run(path, graphical);

    if (is_cat)
        return command_fs_cat(path, graphical);

    if (is_ls)
        return command_fs_list(path, graphical);

    if (is_mkdir)
        return command_fs_path_operation(
            "mkdir", INFINFS_OP_MKDIR, path, graphical);

    if (is_rmdir)
        return command_fs_path_operation(
            "rmdir", INFINFS_OP_RMDIR, path, graphical);

    if (is_touch)
        return command_fs_path_operation(
            "touch", INFINFS_OP_CREATE, path, graphical);

    return command_fs_path_operation(
        "rm", INFINFS_OP_REMOVE, path, graphical);
}

static int command_filesystem_dispatch(
    const char *input, int graphical);


static uint32_t top_active;
static uint32_t top_selected;

static void top_format_u64(uint64_t value, char out[21])
{
    char tmp[21];
    uint32_t n = 0U;

    do {
        tmp[n++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value != 0U && n < 20U);

    for (uint32_t i = 0U; i < n; i++)
        out[i] = tmp[n - i - 1U];

    out[n] = '\0';
}

static void top_format_share(
    uint64_t delta, uint64_t total, char out[12])
{
    if (total == 0U) {
        out[0] = '-';
        out[1] = '-';
        out[2] = '\0';
        return;
    }

    uint64_t tenths = (delta * 1000U) / total;
    char whole[21];
    top_format_u64(tenths / 10U, whole);

    uint32_t i = 0U;
    while (whole[i] != '\0' && i < 7U) {
        out[i] = whole[i];
        i++;
    }

    out[i++] = '.';
    out[i++] = (char)('0' + tenths % 10U);
    out[i++] = '%';
    out[i] = '\0';
}

static uint64_t top_stats[INFINOS_MONITOR_PROCESS_STATS_WORDS];
static char top_shares[INFINOS_MONITOR_PROCESS_COUNT][12];
static uint32_t top_snapshot_valid;

static void top_sample(void)
{
    uint64_t stats[INFINOS_MONITOR_PROCESS_STATS_WORDS];

    if (!monitor_get_process_stats(stats)) {
        top_snapshot_valid = 0U;
        return;
    }

    uint64_t total = stats[INFINOS_MONITOR_PROCESS_TOTAL_INDEX];

    for (uint32_t i = 0U;
         i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
        uint32_t base =
            1U + i * INFINOS_MONITOR_PROCESS_RECORD_WORDS;

        uint64_t scheduled = stats[base + 1U];

        if (total > 0U) {
            top_format_share(scheduled, total, top_shares[i]);
        } else {
            top_shares[i][0] = '-';
            top_shares[i][1] = '-';
            top_shares[i][2] = '\0';
        }
    }

    for (uint32_t i = 0U;
         i < INFINOS_MONITOR_PROCESS_STATS_WORDS; i++) {
        top_stats[i] = stats[i];
    }

    top_snapshot_valid = 1U;
}

static void top_render(void)
{
    static const char *names[INFINOS_MONITOR_PROCESS_COUNT] = {
        "control", "worker", "object_store",
        "infinfs", "wasm", "storage"
    };

    if (!top_snapshot_valid) {
        ramfb_fill_rect(16U, 136U, 992U, 48U, FB_PANEL);
        ramfb_draw_text_large(
            32U, 152U, "PROCESS STATISTICS UNAVAILABLE",
            FB_WHITE, FB_PANEL);
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }

    for (uint32_t i = 0U;
         i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
        uint32_t base =
            1U + i * INFINOS_MONITOR_PROCESS_RECORD_WORDS;
        uint32_t y = 136U + i * 64U;
        uint32_t selected = (i == top_selected);

        uint32_t background = selected ? FB_GREEN : FB_PANEL;
        uint32_t foreground = selected ? FB_BG : FB_WHITE;

        char cycles[21];
        char schedules[21];

        top_format_u64(top_stats[base + 1U], cycles);
        top_format_u64(top_stats[base + 2U], schedules);

        ramfb_fill_rect(16U, y, 992U, 48U, background);

        ramfb_draw_text_large(
            32U, y + 16U, names[i], foreground, background);
        ramfb_draw_text_large(
            240U, y + 16U, top_shares[i], foreground, background);
        ramfb_draw_text_large(
            400U, y + 16U, cycles, foreground, background);
        ramfb_draw_text_large(
            800U, y + 16U, schedules, foreground, background);
    }

    __asm__ volatile("dsb sy" ::: "memory");
}

static void top_refresh(void)
{
    top_sample();
    top_render();
}

static void top_enter(void)
{
    top_selected = 0U;

    ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, RAMFB_HEIGHT, FB_BG);
    ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, 76U, FB_PANEL);

    ramfb_draw_text_large(
        16U, 16U, "INFINOS TOP", FB_CYAN, FB_PANEL);
    ramfb_draw_text_large(
        16U, 48U, "PROCESS MONITOR", FB_MUTED, FB_PANEL);

    ramfb_draw_text_large(
        32U, 96U, "SERVICE", FB_CYAN, FB_BG);
    ramfb_draw_text_large(
        240U, 96U, "CPU%", FB_CYAN, FB_BG);
    ramfb_draw_text_large(
        400U, 96U, "SCHEDULED CYCLES", FB_CYAN, FB_BG);
    ramfb_draw_text_large(
        800U, 96U, "SCHEDULES", FB_CYAN, FB_BG);

    ramfb_fill_rect(0U, 680U, RAMFB_WIDTH, 88U, FB_PANEL);
    ramfb_draw_text_large(
        16U, 696U, "UP/DOWN: SELECT", FB_WHITE, FB_PANEL);
    ramfb_draw_text_large(
        16U, 728U, "R: REFRESH    Q: EXIT",
        FB_GREEN, FB_PANEL);

    top_active = 1U;
    rtc_start();
    top_refresh();
}

static void top_exit(void)
{
    rtc_stop();
    top_active = 0U;
    ramfb_console_ready_screen();
}

static void command_dispatch(const char *input, int graphical)
{
    if (command_filesystem_dispatch(input, graphical))
        return;

    if (command_matches(input, "help")) {
        command_puts(graphical,
            "Commands: help ps mem storage sysinfo version clear "
            "uptime shutdown reboot exit ls mkdir rmdir touch rm write cat run\n");
    } else if (command_matches(input, "top")) {
        if (framebuffer_vaddr != 0U)
            top_enter();
        else
            command_puts(graphical,
                "top requires the framebuffer console.\n");
    } else if (command_matches(input, "ps")) {
        uint64_t process_stats[
            INFINOS_MONITOR_PROCESS_STATS_WORDS];

        command_puts(graphical,
            "INFINOS PROCESS SNAPSHOT\n"
            "ID  SERVICE          CPU%    SCHED CYCLES   SCHEDULES\n"
            "------------------------------------------------\n");

        if (monitor_get_process_stats(process_stats)) {
            static const char *names[INFINOS_MONITOR_PROCESS_COUNT] = {
                "control", "worker", "object_store",
                "infinfs", "wasm", "storage"
            };

            uint64_t core_delta =
                process_stats[INFINOS_MONITOR_PROCESS_TOTAL_INDEX];

            uint32_t interval_valid = core_delta > 0U;

            for (uint32_t i = 0U;
                 i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
                uint32_t base =
                    1U + i * INFINOS_MONITOR_PROCESS_RECORD_WORDS;

                uint64_t scheduled = process_stats[base + 1U];

                command_put_u64(graphical, process_stats[base]);
                command_puts(graphical, "   ");
                command_puts(graphical, names[i]);
                command_puts(graphical, "   ");

                if (interval_valid && core_delta > 0U) {
                    uint64_t cpu_tenths =
                        (scheduled * 1000U) / core_delta;

                    if (cpu_tenths > 1000U) {
                        cpu_tenths = 1000U;
                    }

                    command_put_u64(graphical, cpu_tenths / 10U);
                    command_putc(graphical, '.');
                    command_putc(graphical,
                        (char)('0' + cpu_tenths % 10U));
                    command_puts(graphical, "%");
                } else {
                    command_puts(graphical, "--");
                }

                command_puts(graphical, "   ");
                command_put_u64(graphical, scheduled);
                command_puts(graphical, "   ");
                command_put_u64(graphical, process_stats[base + 2U]);
                command_puts(graphical, "\n");
            }


            command_puts(graphical,
                "\nKERNEL CYCLES / ENTRIES\n");

            for (uint32_t i = 0;
                 i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
                uint32_t base =
                    1U + i * INFINOS_MONITOR_PROCESS_RECORD_WORDS;

                command_puts(graphical, names[i]);
                command_puts(graphical, ": ");
                command_put_u64(graphical, process_stats[base + 3U]);
                command_puts(graphical, " / ");
                command_put_u64(graphical, process_stats[base + 4U]);
                command_puts(graphical, "\n");
            }
        } else {
            command_puts(graphical,
                "Process statistics unavailable\n");
        }

        uint32_t stats[INFINOS_TASK_STATS_RESPONSE_WORDS];

        if (get_worker_task_stats(stats)) {
            command_puts(graphical, "\nWORKER TASK STATISTICS\nQUEUE: ");
            command_put_u64(graphical, stats[2]);
            command_putc(graphical, '/');
            command_put_u64(graphical, stats[1]);

            command_puts(graphical, "\nQUEUED: ");
            command_put_u64(graphical, stats[3]);
            command_puts(graphical, "  RUNNING: ");
            command_put_u64(graphical, stats[4]);

            command_puts(graphical, "\nCOMPLETED: ");
            command_put_u64(graphical, stats[5]);
            command_puts(graphical, "  FAILED: ");
            command_put_u64(graphical, stats[6]);
            command_puts(graphical, "  BLOCKED: ");
            command_put_u64(graphical, stats[7]);

            command_puts(graphical, "\nDAG STATE: ");
            command_put_u64(graphical, stats[8]);
            command_puts(graphical, "\nDAG QUEUED: ");
            command_put_u64(graphical, stats[9]);
            command_puts(graphical, "  RUNNING: ");
            command_put_u64(graphical, stats[10]);

            command_puts(graphical, "\nDAG COMPLETED: ");
            command_put_u64(graphical, stats[11]);
            command_puts(graphical, "  FAILED: ");
            command_put_u64(graphical, stats[12]);
            command_puts(graphical, "\n");
        } else {
            command_puts(graphical,
                "\nWORKER TASK STATISTICS: unavailable\n");
        }
    } else if (command_matches(input, "mem")) {
        command_puts(graphical,
            "INFINOS MEMORY CONFIGURATION\n"
            "WASM allocator pool: 16 MiB\n"
            "WASM linear memory: 64 MiB\n"
            "Object Store staging: 65536 bytes\n"
            "WASM-Control staging: 65536 bytes\n"
            "UART device mapping: 4096 bytes\n"
            "Object Store payload capacity: 1048576 bytes\n"
            "Note: configured capacities, not live RAM usage.\n");
    } else if (command_matches(input, "storage")) {
        microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
        microkit_mr_set(1, INFINFS_OP_STATS);

        microkit_msginfo fs_response = microkit_ppcall(
            INFINFS_CONTROL_CHANNEL,
            microkit_msginfo_new(INFINFS_MSG, 2U));

        if (microkit_msginfo_get_label(fs_response) != 0 ||
            microkit_msginfo_get_count(fs_response) !=
                INFINFS_STATS_RESPONSE_WORDS ||
            microkit_mr_get(0) != INFINFS_STATUS_OK) {
            command_puts(graphical,
                "Filesystem storage statistics unavailable.\n");
        } else {
            uint32_t mounted = (uint32_t)microkit_mr_get(1);
            uint32_t ready = (uint32_t)microkit_mr_get(2);
            uint64_t sectors =
                ((uint64_t)(uint32_t)microkit_mr_get(4) << 32) |
                (uint32_t)microkit_mr_get(3);
            uint32_t sector_size = (uint32_t)microkit_mr_get(5);
            uint32_t used_nodes = (uint32_t)microkit_mr_get(6);
            uint32_t total_nodes = (uint32_t)microkit_mr_get(7);
            uint64_t capacity_bytes = sectors * sector_size;

            command_puts(graphical,
                "INFINOS PHYSICAL STORAGE\nDevice: ");
            command_puts(graphical, ready ? "READY\n" : "NOT READY\n");
            command_puts(graphical, "Capacity: ");
            command_put_u64(graphical, capacity_bytes);
            command_puts(graphical, " bytes (");
            command_put_u64(graphical, sectors);
            command_puts(graphical, " sectors)\nFilesystem: ");
            command_puts(graphical, mounted ? "MOUNTED\n" : "VOLATILE / NOT MOUNTED\n");
            command_puts(graphical, "Namespace nodes: ");
            command_put_u64(graphical, used_nodes);
            command_putc(graphical, '/');
            command_put_u64(graphical, total_nodes);
            command_puts(graphical, " used\n");
        }

        microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
        microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_STATS);

        microkit_msginfo object_response = microkit_ppcall(
            INFINOS_OBJECT_STORE_CHANNEL,
            microkit_msginfo_new(
                INFINOS_OBJECT_STORE_MSG,
                INFINOS_OBJECT_STORE_STATS_REQUEST_WORDS));

        if (microkit_msginfo_get_label(object_response) != 0 ||
            microkit_msginfo_get_count(object_response) !=
                INFINOS_OBJECT_STORE_STATS_RESPONSE_WORDS ||
            microkit_mr_get(0) != INFINOS_OBJECT_STORE_STATUS_OK) {
            command_puts(graphical,
                "Persistent Object Store statistics unavailable.\n");
        } else {
            command_puts(graphical,
                "PERSISTENT OBJECT STORE\nObjects: ");
            command_put_u64(graphical, microkit_mr_get(1));
            command_putc(graphical, '/');
            command_put_u64(graphical, microkit_mr_get(2));
            command_puts(graphical, "\nPayload used: ");
            command_put_u64(graphical, microkit_mr_get(3));
            command_puts(graphical, " bytes\nPayload capacity: ");
            command_put_u64(graphical, microkit_mr_get(4));
            command_puts(graphical, " bytes\nFree object slots: ");
            command_put_u64(graphical, microkit_mr_get(5));
            command_puts(graphical, "\n");
        }
    } else if (command_matches(input, "sysinfo")) {
        command_puts(graphical,
            "INFINOS SYSTEM INFORMATION\n"
            "System: InfinOS\n"
            "Architecture: AArch64\n"
            "Platform: QEMU virt\n"
            "Framework: Microkit 2.4.0\n"
            "Runtime: WebAssembly (WASM)\n"
            "Protection domains: 6\n");
    } else if (command_matches(input, "version")) {
        command_puts(graphical,
            "InfinOS development build\nArchitecture: AArch64\n");
    } else if (command_matches(input, "clear")) {
        if (graphical) {
            ramfb_fill_rect(0U, 0U, RAMFB_WIDTH, RAMFB_HEIGHT, FB_BG);
            console_cursor_x = 16U;
            console_cursor_y = 16U;
        } else {
            uart_puts("\033[2J\033[H");
        }
    } else if (command_matches(input, "uptime")) {
        command_puts(graphical,
            "Uptime is not yet available from the system timer.\n");
    } else if (command_matches(input, "shutdown") ||
               command_matches(input, "exit")) {
        command_puts(graphical, "INFINOS|SHUTDOWN_REQUEST\n");
    } else if (command_matches(input, "reboot")) {
        command_puts(graphical,
            "Reboot is not supported by the current platform interface.\n");
    } else if (input[0] != 0) {
        command_puts(graphical, "Unknown command. Type help.\n");
    }
}

static void console_key(uint16_t code, uint32_t value)
{
    if (code == 29U || code == 24U) {
        uart_puts("INFINOS|KEY_TRACE: code=");
        uart_put_u64(code);
        uart_puts(" value=");
        uart_put_u64(value);
        uart_puts(" editor=");
        uart_put_u64((uint32_t)editor.active);
        uart_puts(" graphical=");
        uart_put_u64((uint32_t)editor.graphical);
        uart_puts(" left_ctrl=");
        uart_put_u64((uint32_t)console_left_ctrl);
        uart_puts(" right_ctrl=");
        uart_put_u64((uint32_t)console_right_ctrl);
        uart_puts("\\r\n");
    }

    static const char normal[59] = {
        [2]='1',[3]='2',[4]='3',[5]='4',[6]='5',
        [7]='6',[8]='7',[9]='8',[10]='9',[11]='0',
        [12]='-',[13]='=',
        [16]='q',[17]='w',[18]='e',[19]='r',[20]='t',
        [21]='y',[22]='u',[23]='i',[24]='o',[25]='p',
        [26]='[',[27]=']',
        [30]='a',[31]='s',[32]='d',[33]='f',[34]='g',
        [35]='h',[36]='j',[37]='k',[38]='l',
        [39]=';',[40]='\'',[41]='`',
        [43]='\\',
        [44]='z',[45]='x',[46]='c',[47]='v',[48]='b',
        [49]='n',[50]='m',[51]=',',[52]='.',
        [53]='/',[57]=' '
    };

    static const char shifted[59] = {
        [2]='!',[3]='@',[4]='#',[5]='$',[6]='%',
        [7]='^',[8]='&',[9]='*',[10]='(',[11]=')',
        [12]='_',[13]='+',
        [16]='Q',[17]='W',[18]='E',[19]='R',[20]='T',
        [21]='Y',[22]='U',[23]='I',[24]='O',[25]='P',
        [26]='{',[27]='}',
        [30]='A',[31]='S',[32]='D',[33]='F',[34]='G',
        [35]='H',[36]='J',[37]='K',[38]='L',
        [39]=':',[40]='"',[41]='~',
        [43]='|',
        [44]='Z',[45]='X',[46]='C',[47]='V',[48]='B',
        [49]='N',[50]='M',[51]='<',[52]='>',
        [53]='?',[57]=' '
    };

    if (code == 42U) {
        console_left_shift = (value != 0U);
        return;
    }

    if (code == 54U) {
        console_right_shift = (value != 0U);
        return;
    }

    if (code == 29U) {
        console_left_ctrl = (value != 0U);
        return;
    }

    if (code == 97U) {
        console_right_ctrl = (value != 0U);
        return;
    }

    if (value == 0U)
        return;

    if (top_active) {
        if (code == 103U) {
            if (top_selected > 0U)
                top_selected--;
            top_render();
        } else if (code == 108U) {
            if (top_selected + 1U < INFINOS_MONITOR_PROCESS_COUNT)
                top_selected++;
            top_render();
        } else if (code == 16U) {
            top_exit();
        } else if (code == 19U) {
            top_refresh();
        }
        return;
    }

    if (recovery_prompt_active) {
        if (value == 1U) {
            char key = 0;
            if (code == 25U) key = 'p';
            if (code == 17U) key = 'w';
            if (code == 21U) key = 'y';
            recovery_handle_key(key != 0 ? key : 0x01);
        }
        return;
    }

    if (editor.active && editor.graphical) {
        int ctrl = console_left_ctrl || console_right_ctrl;

        if (ctrl && code == 24U) {
            uart_puts("INFINOS|SAVE_TRACE: CTRL_O_MATCHED\r\n");
            editor_handle_key(15);
        } else if (ctrl && code == 45U) {
            editor_handle_key(24);
        } else if (code == 103U || code == 108U ||
                   code == 105U || code == 106U) {
            char direction = code == 103U ? 'A' :
                             code == 108U ? 'B' :
                             code == 105U ? 'D' : 'C';
            editor_handle_key(27);
            editor_handle_key('[');
            editor_handle_key(direction);
        } else if (code == 14U) {
            editor_handle_key(127);
        } else if (code == 28U) {
            editor_handle_key('\n');
        } else {
            unsigned char key = 0U;
            if (code < sizeof(normal)) {
                int letter = normal[code] >= 'a' &&
                             normal[code] <= 'z';
                int shift = console_left_shift || console_right_shift;
                int use_shift = letter ? (shift ^ console_caps) : shift;
                key = (unsigned char)(use_shift ? shifted[code] : normal[code]);
            }
            if (key != 0U)
                editor_handle_key((char)key);
        }

        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }

    /* Linux input-event codes: KEY_UP=103, KEY_DOWN=108. */
    if (code == 103U) {
        if (value == 1U && console_history_position > 0U) {
            console_history_position--;
            console_history_load(console_history_position);
        }
        return;
    }

    if (code == 108U) {
        if (value == 1U &&
            console_history_position < console_history_count) {
            console_history_position++;
            console_history_load(console_history_position);
        }
        return;
    }

    if (code == 58U) {
        if (value == 1U)
            console_caps = !console_caps;
        return;
    }

    unsigned char ch = 0U;
    if (code < sizeof(normal)) {
        int is_letter =
            normal[code] >= 'a' && normal[code] <= 'z';
        int shift_pressed =
            console_left_shift || console_right_shift;
        int use_shift = is_letter
            ? (shift_pressed ^ console_caps)
            : shift_pressed;

        ch = (unsigned char)(
            use_shift ? shifted[code] : normal[code]
        );
    }

    if (code == 14U) {
        if (console_input_length > 0U) {
            console_input_length--;
            if (console_cursor_x > CONSOLE_LEFT) {
                console_cursor_x -= CONSOLE_CHAR;
            } else if (console_cursor_y > 16U) {
                console_cursor_y -= CONSOLE_LINE;
                console_cursor_x = RAMFB_WIDTH - CONSOLE_CHAR;
            }
            ramfb_draw_char_large(console_cursor_x, console_cursor_y,
                                  ' ', FB_WHITE, FB_BG);
            console_input[console_input_length] = 0;
        }
        return;
    }

    if (code == 28U) {
        console_input[console_input_length] = 0;
        console_history_add();
        console_newline();

        command_dispatch(console_input, 1);

        console_input_length = 0U;
        console_input[0] = 0;
        if (!editor.active)
            console_prompt();
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }

    if (ch == 0U || console_input_length >= sizeof(console_input) - 1U)
        return;

    console_input[console_input_length++] = (char)ch;
    console_input[console_input_length] = 0;
    console_emit_char(ch, FB_WHITE);
    __asm__ volatile("dsb sy" ::: "memory");
}
static void virtio_keyboard_irq(void)
{
    uint32_t status = *virtio_kbd_reg(0x060U);

    if (status != 0U) {
        *virtio_kbd_reg(0x064U) = status;
    }

    if (virtio_kbd_ready != 0 && (status & 1U) != 0U) {
        volatile uint8_t *queue =
            (volatile uint8_t *)virtio_keyboard_queue_vaddr;

        volatile uint16_t *used_idx =
            (volatile uint16_t *)(queue + VKBD_USED_OFFSET + 2U);

        volatile struct virtio_kbd_used_elem *used =
            (volatile struct virtio_kbd_used_elem *)
            (queue + VKBD_USED_OFFSET + 4U);

        volatile uint16_t *avail_idx =
            (volatile uint16_t *)(queue + VKBD_QUEUE_SIZE * 16U + 2U);

        volatile uint16_t *avail_ring =
            (volatile uint16_t *)(queue + VKBD_QUEUE_SIZE * 16U + 4U);

        int repost = 0;
        virtio_kbd_barrier();

        while (virtio_kbd_last_used != *used_idx) {
            uint16_t slot =
                (uint16_t)(virtio_kbd_last_used % VKBD_QUEUE_SIZE);
            uint32_t id = used[slot].id;

            if (id < VKBD_QUEUE_SIZE) {
                volatile struct virtio_kbd_event *event =
                    (volatile struct virtio_kbd_event *)
                    (queue + VKBD_EVENT_OFFSET + id * 8U);

                if (event->type == VKBD_EVENT_KEY &&
                    event->value <= 2U) {
                    console_key(event->code, event->value);
                    uart_puts("INFINOS|KEY: code=");
                    uart_put_u64(event->code);
                    uart_puts("\r\n");
                }

                uint16_t next = *avail_idx;
                avail_ring[next % VKBD_QUEUE_SIZE] = (uint16_t)id;
                *avail_idx = (uint16_t)(next + 1U);
                repost = 1;
            }

            virtio_kbd_last_used++;
        }

        if (repost) {
            virtio_kbd_barrier();
            *virtio_kbd_reg(0x050U) = 0U;
        }
    }

    microkit_irq_ack(5U);
}

static int fwcfg_ramfb_configure(uint16_t selector)
{
    volatile uint8_t *config =
        (volatile uint8_t *)(fwcfg_dma_vaddr +
                             FWCFG_DMA_BUFFER_OFFSET);

    const uint32_t width = 1024U;
    const uint32_t height = 768U;
    const uint32_t stride = width * 4U;
    const uint32_t fourcc = 0x34325258U; /* XRGB8888 */

    if (framebuffer_vaddr == 0U ||
        framebuffer_paddr == 0U) {
        return 0;
    }

    if ((uint64_t)stride * height > 0x400000U) {
        return 0;
    }

    fwcfg_store_be64(config, (uint64_t)framebuffer_paddr);
    fwcfg_store_be32(config + 8U, fourcc);
    fwcfg_store_be32(config + 12U, 0U);
    fwcfg_store_be32(config + 16U, width);
    fwcfg_store_be32(config + 20U, height);
    fwcfg_store_be32(config + 24U, stride);

    __asm__ volatile("dsb sy" ::: "memory");

    return fwcfg_dma_transfer(
        selector, FWCFG_DMA_WRITE, 28U);
}

static void fwcfg_ramfb_directory_probe(void)
{
    volatile uint8_t *buffer =
        (volatile uint8_t *)(fwcfg_dma_vaddr +
                             FWCFG_DMA_BUFFER_OFFSET);

    uart_puts("  FW_CFG: reading file directory...\r\n");

    if (!fwcfg_dma_transfer(FWCFG_FILE_DIR, FWCFG_DMA_READ, 4U)) {
        uart_puts("  [FAIL] FW_CFG DMA directory count\r\n");
        return;
    }

    uint32_t count = fwcfg_load_be32(buffer);

    if (count > ((FWCFG_DMA_BUFFER_SIZE - 4U) / 64U)) {
        uart_puts("  [FAIL] FW_CFG directory too large\r\n");
        return;
    }

    size_t directory_size = 4U + ((size_t)count * 64U);

    if (!fwcfg_dma_transfer(FWCFG_FILE_DIR, FWCFG_DMA_READ,
                            directory_size)) {
        uart_puts("  [FAIL] FW_CFG DMA directory read\r\n");
        return;
    }

    uart_puts("  [OK] FW_CFG file directory read\r\n");

    for (uint32_t i = 0U; i < count; i++) {
        volatile uint8_t *entry = buffer + 4U + ((size_t)i * 64U);
        volatile uint8_t *name = entry + 8U;

        if (fwcfg_name_is(name, "etc/ramfb")) {
            uint16_t selector =
                (uint16_t)(((uint16_t)entry[4] << 8) |
                           (uint16_t)entry[5]);

            uart_puts("  [OK] RAMFB entry found\r\n");

            if (fwcfg_ramfb_configure(selector)) {
                uart_puts("  [OK] RAMFB configured: 1024x768\r\n");
                ramfb_console_boot_screen();
                uart_puts("  [OK] RAMFB graphical console drawn\r\n");
            } else {
                uart_puts("  [FAIL] RAMFB configuration\r\n");
            }
            return;
        }
    }

    uart_puts("  [FAIL] RAMFB entry not found\r\n");
}


static void fwcfg_import_file(void)
{
    volatile uint8_t *buffer =
        (volatile uint8_t *)(fwcfg_dma_vaddr +
                             FWCFG_DMA_BUFFER_OFFSET);

    uint16_t data_selector = 0U;
    uint16_t path_selector = 0U;
    uint32_t data_size = 0U;
    uint32_t path_size = 0U;
    int found_data = 0;
    int found_path = 0;

    if (fwcfg_dma_vaddr == 0U || fwcfg_dma_paddr == 0U) {
        return;
    }

    if (!fwcfg_dma_transfer(FWCFG_FILE_DIR, FWCFG_DMA_READ, 4U)) {
        uart_puts("FWCFG_UPLOAD: directory read failed\r\n");
        return;
    }

    uint32_t count = fwcfg_load_be32(buffer);

    if (count > ((FWCFG_DMA_BUFFER_SIZE - 4U) / 64U)) {
        uart_puts("FWCFG_UPLOAD: invalid directory size\r\n");
        return;
    }

    size_t directory_size = 4U + ((size_t)count * 64U);

    if (!fwcfg_dma_transfer(FWCFG_FILE_DIR, FWCFG_DMA_READ,
                            directory_size)) {
        uart_puts("FWCFG_UPLOAD: directory DMA failed\r\n");
        return;
    }

    for (uint32_t i = 0U; i < count; i++) {
        volatile uint8_t *entry =
            buffer + 4U + ((size_t)i * 64U);
        volatile uint8_t *name = entry + 8U;

        if (fwcfg_name_is(name, "opt/infinos/upload-data")) {
            data_size = fwcfg_load_be32(entry);
            data_selector =
                (uint16_t)(((uint16_t)entry[4] << 8) |
                           (uint16_t)entry[5]);
            found_data = 1;
        } else if (fwcfg_name_is(name, "opt/infinos/upload-path")) {
            path_size = fwcfg_load_be32(entry);
            path_selector =
                (uint16_t)(((uint16_t)entry[4] << 8) |
                           (uint16_t)entry[5]);
            found_path = 1;
        }
    }

    /* No upload was requested: normal startup is silent. */
    if (!found_data && !found_path) {
        return;
    }

    if (!found_data && !found_path) {
        return;
    }

    if (!found_data || !found_path ||
        data_size == 0U || data_size > FWCFG_DMA_BUFFER_SIZE ||
        data_size > INFINFS_MAX_FILE_SIZE ||
        path_size == 0U || path_size > INFINFS_PATH_MAX) {
        uart_puts("FWCFG_UPLOAD: missing entries or invalid sizes\r\n");
        return;
    }

    char path[INFINFS_PATH_MAX];

    if (!fwcfg_dma_transfer(path_selector, FWCFG_DMA_READ, path_size)) {
        uart_puts("FWCFG_UPLOAD: path read failed\r\n");
        return;
    }

    /* QEMU string entries may include a trailing NUL. */
    if (buffer[path_size - 1U] == 0U) {
        path_size--;
    }

    if (path_size == 0U || path_size >= INFINFS_PATH_MAX ||
        buffer[0] != (uint8_t)'/') {
        uart_puts("FWCFG_UPLOAD: invalid destination path\r\n");
        return;
    }

    for (size_t i = 0U; i < path_size; i++) {
        if (buffer[i] == 0U) {
            uart_puts("FWCFG_UPLOAD: invalid path contents\r\n");
            return;
        }
        path[i] = (char)buffer[i];
    }
    path[path_size] = '\0';

    /* Never overwrite an existing destination. */
    for (size_t i = 0U; i < path_size; i++) {
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];
    }

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_LOOKUP);
    microkit_mr_set(2, path_size);

    microkit_msginfo lookup_response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_PATH_REQUEST_WORDS));

    if (microkit_msginfo_get_label(lookup_response) != 0 ||
        microkit_msginfo_get_count(lookup_response) !=
            INFINFS_LOOKUP_RESPONSE_WORDS) {
        uart_puts("FWCFG_UPLOAD: destination lookup failed\r\n");
        return;
    }

    uint32_t lookup_status = (uint32_t)microkit_mr_get(0);

    if (lookup_status == INFINFS_STATUS_OK) {
        uart_puts("FWCFG_UPLOAD: destination already exists; refusing overwrite\r\n");
        return;
    }

    if (lookup_status != INFINFS_STATUS_NOT_FOUND) {
        uart_puts("FWCFG_UPLOAD: destination lookup returned unexpected status\r\n");
        return;
    }

    if (path_size + data_size > INFINFS_CONTROL_STAGING_SIZE) {
        uart_puts("FWCFG_UPLOAD: staging limit exceeded\r\n");
        return;
    }

    if (!fwcfg_dma_transfer(data_selector, FWCFG_DMA_READ, data_size)) {
        uart_puts("FWCFG_UPLOAD: data read failed\r\n");
        return;
    }

    for (size_t i = 0U; i < path_size; i++) {
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];
    }

    for (size_t i = 0U; i < data_size; i++) {
        FILESYSTEM_CONTROL_STAGING[path_size + i] = buffer[i];
    }

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_WRITE);
    microkit_mr_set(2, path_size);
    microkit_mr_set(3, data_size);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_WRITE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != INFINFS_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK ||
        microkit_mr_get(1) != data_size) {
        uart_puts("FWCFG_UPLOAD: filesystem write failed\r\n");
        return;
    }

    uart_puts("FWCFG_UPLOAD: SUCCESS\r\n");
}


static int infinfs_path_request(uint32_t operation, const char *path)
{
    size_t length = 0U;
    while (path[length] != '\0') {
        length++;
    }

    if (length == 0U || length >= INFINFS_PATH_MAX) {
        return 0;
    }

    for (size_t i = 0; i < length; i++) {
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];
    }

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, operation);
    microkit_mr_set(2, length);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_PATH_REQUEST_WORDS));

    return microkit_msginfo_get_label(response) == 0 &&
           microkit_msginfo_get_count(response) == INFINFS_RESPONSE_WORDS &&
           microkit_mr_get(0) == INFINFS_STATUS_OK;
}

static int test_infinfs_storage(void)
{
    microkit_dbg_puts(
        "INFINOS|STORAGE_TEST: requesting sector read through filesystem\n");

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_INIT);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(
            INFINFS_MSG,
            INFINFS_INIT_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != INFINFS_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK) {
        microkit_dbg_puts(
            "INFINOS|STORAGE_TEST: FAIL: filesystem request rejected\n");
        return 0;
    }

    microkit_dbg_puts(
        "INFINOS|STORAGE_TEST: PASS: sector read through filesystem IPC\n");
    return 1;
}

static int query_infinfs_recovery(
    uint32_t *state, uint32_t *mounted)
{
    if (state == 0 || mounted == 0) {
        return 0;
    }

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_RECOVERY_STATUS);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, 2U));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINFS_RECOVERY_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK ||
        microkit_mr_get(3) != INFINFS_RECOVERY_RESPONSE_WORDS) {
        return 0;
    }

    *state = (uint32_t)microkit_mr_get(1);
    *mounted = (uint32_t)microkit_mr_get(2);

    return 1;
}

static int recovery_protocol_call(
    uint32_t operation, uint32_t expected_words)
{
    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, operation);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, 2U));

    return microkit_msginfo_get_label(response) == 0 &&
           microkit_msginfo_get_count(response) == expected_words &&
           microkit_mr_get(0) == INFINFS_STATUS_OK;
}

static void recovery_draw_progress(
    uint32_t x, uint32_t y, uint32_t completed, uint32_t total)
{
    uint32_t percent = (uint32_t)(
        ((uint64_t)completed * 100U) / total);

    ramfb_draw_char_large(
        x, y, (unsigned char)('0' + (percent / 100U)), FB_CYAN, FB_BG);
    ramfb_draw_char_large(
        x + CONSOLE_CHAR, y,
        (unsigned char)('0' + ((percent / 10U) % 10U)), FB_CYAN, FB_BG);
    ramfb_draw_char_large(
        x + (2U * CONSOLE_CHAR), y,
        (unsigned char)('0' + (percent % 10U)), FB_CYAN, FB_BG);
    ramfb_draw_char_large(
        x + (3U * CONSOLE_CHAR), y, '%', FB_CYAN, FB_BG);

    __asm__ volatile("dsb sy" ::: "memory");
}

static int request_infinfs_recovery_format(void)
{
    uint32_t completed = 0U;
    uint32_t total = 0U;
    uint32_t previous = 0U;
    uint32_t progress_x;
    uint32_t progress_y;

    microkit_dbg_puts(
        "INFINOS|RECOVERY: starting incremental disk format\n");

    if (!recovery_protocol_call(
            INFINFS_OP_RECOVERY_BEGIN, INFINFS_RESPONSE_WORDS)) {
        return 0;
    }

    console_write("Erasing disk: ");
    progress_x = console_cursor_x;
    progress_y = console_cursor_y;
    recovery_draw_progress(progress_x, progress_y, 0U, 100U);

    for (;;) {
        microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
        microkit_mr_set(1, INFINFS_OP_RECOVERY_STEP);

        microkit_msginfo response = microkit_ppcall(
            INFINFS_CONTROL_CHANNEL,
            microkit_msginfo_new(INFINFS_MSG, 2U));

        if (microkit_msginfo_get_label(response) != 0 ||
            microkit_msginfo_get_count(response) !=
                INFINFS_RECOVERY_PROGRESS_WORDS ||
            microkit_mr_get(0) != INFINFS_STATUS_OK ||
            microkit_mr_get(3) != INFINFS_RECOVERY_PROGRESS_WORDS) {
            (void)recovery_protocol_call(
                INFINFS_OP_RECOVERY_ABORT, INFINFS_RESPONSE_WORDS);
            return 0;
        }

        completed = (uint32_t)microkit_mr_get(1);
        total = (uint32_t)microkit_mr_get(2);

        if (total == 0U || completed > total ||
            completed <= previous) {
            (void)recovery_protocol_call(
                INFINFS_OP_RECOVERY_ABORT, INFINFS_RESPONSE_WORDS);
            return 0;
        }

        recovery_draw_progress(
            progress_x, progress_y, completed, total);
        previous = completed;

        if (completed == total) {
            break;
        }
    }

    console_write("\n");

    if (!recovery_protocol_call(
            INFINFS_OP_RECOVERY_FINISH, INFINFS_RESPONSE_WORDS)) {
        (void)recovery_protocol_call(
            INFINFS_OP_RECOVERY_ABORT, INFINFS_RESPONSE_WORDS);
        return 0;
    }

    microkit_dbg_puts(
        "INFINOS|RECOVERY: incremental disk format complete\n");

    return 1;
}

static int test_infinfs(void)
{
    static const char path[] = "/infinfs-selftest.tmp";
    static const uint8_t payload[] = "InfinFS authorized read";
    const size_t path_length = sizeof(path) - 1U;
    const size_t payload_size = sizeof(payload) - 1U;

    microkit_dbg_puts("INFINOS|INFINFS_TEST: starting\n");

    /*
     * Never overwrite an existing file. Check whether the dedicated
     * self-test path is already present before attempting CREATE.
     */
    for (size_t i = 0; i < path_length; i++) {
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];
    }

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_LOOKUP);
    microkit_mr_set(2, path_length);

    microkit_msginfo preflight = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_PATH_REQUEST_WORDS));

    if (microkit_msginfo_get_label(preflight) != 0 ||
        microkit_msginfo_get_count(preflight) !=
            INFINFS_LOOKUP_RESPONSE_WORDS) {
        microkit_dbg_puts(
            "INFINOS|INFINFS_TEST: FAIL: preflight lookup IPC\n");
        return 0;
    }

    uint32_t preflight_status = (uint32_t)microkit_mr_get(0);

    if (preflight_status == INFINFS_STATUS_OK) {
        microkit_dbg_puts(
            "INFINOS|INFINFS_TEST: SKIP: test file already exists\n");
        return 2;
    }

    if (preflight_status != INFINFS_STATUS_NOT_FOUND) {
        microkit_dbg_puts(
            "INFINOS|INFINFS_TEST: FAIL: preflight lookup status\n");
        return 0;
    }

    /* Create the filesystem node only after confirming it is absent. */
    if (!infinfs_path_request(INFINFS_OP_CREATE, path)) {
        microkit_dbg_puts("INFINOS|INFINFS_TEST: FAIL: create\n");
        return 0;
    }

    /* WRITE uses path bytes followed immediately by file bytes. */
    for (size_t i = 0; i < path_length; i++) {
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];
    }

    for (size_t i = 0; i < payload_size; i++) {
        FILESYSTEM_CONTROL_STAGING[path_length + i] = payload[i];
    }

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_WRITE);
    microkit_mr_set(2, path_length);
    microkit_mr_set(3, payload_size);

    microkit_msginfo response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_WRITE_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != INFINFS_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK) {
        microkit_dbg_puts("INFINOS|INFINFS_TEST: FAIL: write\n");
        return 0;
    }

    /* LOOKUP retrieves the Object Store object ID in six response words. */
    for (size_t i = 0; i < path_length; i++) {
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];
    }

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_LOOKUP);
    microkit_mr_set(2, path_length);

    response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_PATH_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINFS_LOOKUP_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINFS_STATUS_OK ||
        microkit_mr_get(1) != payload_size) {
        microkit_dbg_puts("INFINOS|INFINFS_TEST: FAIL: lookup response\n");
        return 0;
    }

    uint64_t object_words[INFINFS_OBJECT_ID_WORDS];
    uint8_t object_id[32];

    for (size_t i = 0; i < INFINFS_OBJECT_ID_WORDS; i++) {
        object_words[i] = microkit_mr_get((seL4_Uint8)(i + 2U));

        for (size_t byte = 0; byte < 8U; byte++) {
            object_id[i * 8U + byte] =
                (uint8_t)(object_words[i] >> (byte * 8U));
        }
    }

    /* Obtain a Monitor lease for this exact filesystem object. */
    if (!monitor_authorize_object(
            object_id, INFINOS_MONITOR_MAX_LEASE_TICKS,
            &filesystem_lease_id)) {
        microkit_dbg_puts("INFINOS|INFINFS_TEST: FAIL: authorize\n");
        return 0;
    }

    /* READ requires a NUL-terminated path in shared staging. */
    for (size_t i = 0; i < path_length; i++) {
        FILESYSTEM_CONTROL_STAGING[i] = (uint8_t)path[i];
    }
    FILESYSTEM_CONTROL_STAGING[path_length] = '\0';

    microkit_mr_set(0, INFINFS_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINFS_OP_READ);
    microkit_mr_set(2, filesystem_lease_id);

    for (size_t i = 0; i < INFINFS_OBJECT_ID_WORDS; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), object_words[i]);
    }

    response = microkit_ppcall(
        INFINFS_CONTROL_CHANNEL,
        microkit_msginfo_new(INFINFS_MSG, INFINFS_READ_REQUEST_WORDS));

    /* Save the filesystem response before another IPC overwrites the MRs. */
    uint32_t filesystem_read_label =
        microkit_msginfo_get_label(response);
    uint32_t filesystem_read_count =
        microkit_msginfo_get_count(response);
    uint64_t filesystem_read_status = microkit_mr_get(0);
    uint64_t filesystem_read_size = microkit_mr_get(1);

    /* Release the filesystem authorization even when READ fails. */
    uint32_t filesystem_revoke_status =
        monitor_revoke_raw(filesystem_lease_id, object_words);

    if (filesystem_revoke_status != INFINOS_MONITOR_STATUS_OK) {
        microkit_dbg_puts(
            "INFINOS|INFINFS_TEST: FAIL: lease cleanup\n");
        return 0;
    }

    if (filesystem_read_label != 0 ||
        filesystem_read_count != INFINFS_RESPONSE_WORDS ||
        filesystem_read_status != INFINFS_STATUS_OK ||
        filesystem_read_size != payload_size) {
        microkit_dbg_puts("INFINOS|INFINFS_TEST: FAIL: authorized read\n");
        return 0;
    }

    for (size_t i = 0; i < payload_size; i++) {
        if (FILESYSTEM_CONTROL_STAGING[i] != payload[i]) {
            microkit_dbg_puts("INFINOS|INFINFS_TEST: FAIL: data mismatch\n");
            return 0;
        }
    }

    microkit_dbg_puts(
        "INFINOS|INFINFS_TEST: PASS: create/write/lookup/authorize/read\n");
    return 1;
}

void init(void)
{
    int ipc_ok;
    int object_store_ok;
    int storage_ok;
    int recovery_status_ok;
    int recovery_pending = 0;
    uint32_t recovery_state = INFINFS_RECOVERY_UNAVAILABLE;
    uint32_t recovery_mounted = 0U;
    int filesystem_ok = 0;
    int task_queue_ok = 0;
    int task_dag_ok = 0;

    ipc_tests_passed = 0U;
    ipc_tests_failed = 0U;

    microkit_dbg_puts("INFINOS|CONTROL: started\n");

    /* Platform interfaces must be available before diagnostics. */
    uart_init();
    uart_puts("\r\n--- FW_CFG diagnostic ---\r\n");
    if (fwcfg_probe()) {
        fwcfg_ramfb_directory_probe();
    }
    uart_puts("--- End FW_CFG diagnostic ---\r\n");

    virtio_keyboard_init();
    uart_puts("\r\nINFINOS: startup diagnostics\r\n");

    /* Independent IPC protocol checks: always run all seven. */
    CHECK_IPC("valid request",
              INFINOS_MSG_TASK, 3,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_OK);

    CHECK_IPC("invalid message label",
              99, 3,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_INVALID);

    CHECK_IPC("short message",
              INFINOS_MSG_TASK, 2,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_INVALID);

    CHECK_IPC("oversized application message",
              INFINOS_MSG_TASK, 17,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_INVALID);

    CHECK_IPC("unsupported protocol version",
              INFINOS_MSG_TASK, 3,
              99,
              INFINOS_TASK_ECHO, 42,
              INFINOS_STATUS_UNSUPPORTED_VERSION);

    CHECK_IPC("unsupported task",
              INFINOS_MSG_TASK, 3,
              INFINOS_PROTOCOL_VERSION,
              99, 42,
              INFINOS_STATUS_DENIED);

    CHECK_IPC("invalid task payload",
              INFINOS_MSG_TASK, 3,
              INFINOS_PROTOCOL_VERSION,
              INFINOS_TASK_ECHO, 43,
              INFINOS_STATUS_INVALID);

    ipc_ok = ipc_tests_failed == 0U && ipc_tests_passed == 7U;

    if (ipc_ok) {
        microkit_dbg_puts("INFINOS|IPC_TEST: PASS: 7 checks\n");
    } else {
        microkit_dbg_puts("INFINOS|IPC_TEST: DEGRADED\n");
    }

    /*
     * Initialize InfinFS first. Its passive-domain initialization
     * probes the disk and formats it only if every sector is zero.
     */
    storage_ok = test_infinfs_storage();

    recovery_status_ok = query_infinfs_recovery(
        &recovery_state, &recovery_mounted);

    if (!recovery_status_ok) {
        microkit_dbg_puts(
            "INFINOS|RECOVERY: STATUS QUERY FAILED\n");
    } else {
        microkit_dbg_puts(
            recovery_state == INFINFS_RECOVERY_NORMAL
                ? "INFINOS|RECOVERY: STATE NORMAL\\n"
                : recovery_state == INFINFS_RECOVERY_CORRUPT
                    ? "INFINOS|RECOVERY: STATE CORRUPT\\n"
                    : recovery_state == INFINFS_RECOVERY_IO_ERROR
                        ? "INFINOS|RECOVERY: STATE IO_ERROR\\n"
                        : "INFINOS|RECOVERY: STATE UNAVAILABLE_OR_UNKNOWN\n");

        microkit_dbg_puts(
            recovery_mounted
                ? "INFINOS|RECOVERY: MOUNTED YES\\n"
                : "INFINOS|RECOVERY: MOUNTED NO\n");
    }

    if (recovery_status_ok) {
        recovery_pending =
            recovery_state == INFINFS_RECOVERY_CORRUPT ||
            recovery_state == INFINFS_RECOVERY_IO_ERROR;

        microkit_dbg_puts(
            recovery_state == INFINFS_RECOVERY_CORRUPT
                ? "INFINOS|RECOVERY: CORRUPT: disk preserved\n"
                : recovery_state == INFINFS_RECOVERY_IO_ERROR
                    ? "INFINOS|RECOVERY: IO_ERROR: disk preserved\n"
                    : "INFINOS|RECOVERY: STATUS RECEIVED\n");
    } else {
        microkit_dbg_puts(
            "INFINOS|RECOVERY: status query failed\n");
    }

    recovery_format_allowed =
        recovery_status_ok &&
        recovery_state == INFINFS_RECOVERY_CORRUPT &&
        recovery_mounted == 0U;

    if (!storage_ok) {
        microkit_dbg_puts("INFINOS|STORAGE_TEST: FAIL\n");
    }

    if (!recovery_status_ok || recovery_pending) {
        microkit_dbg_puts(
            "INFINOS|INFINFS_TEST: SKIP: recovery pending\n");
    } else if (storage_ok) {
        filesystem_ok = test_infinfs();

        if (filesystem_ok == 0) {
            microkit_dbg_puts("INFINOS|INFINFS_TEST: FAIL\n");
        } else if (filesystem_ok == 2) {
            microkit_dbg_puts("INFINOS|INFINFS_TEST: SKIP\n");
            fwcfg_import_file();
        } else if (filesystem_ok == 1) {
            fwcfg_import_file();
        }
    } else {
        microkit_dbg_puts(
            "INFINOS|INFINFS_TEST: SKIP: storage unavailable\n");
    }

    if (!recovery_status_ok || recovery_pending) {
        object_store_ok = 0;
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE_TEST: SKIP: recovery pending\n");
    } else {
        object_store_ok = test_object_store();

        if (object_store_ok) {
            microkit_dbg_puts(
                "INFINOS|OBJECT_STORE_TEST: PASS: publish/get round-trip\n");
        } else {
            microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL\n");
        }
    }

    /* Task tests require a valid published object. */
    if (object_store_ok) {
        microkit_dbg_puts(
            "INFINOS|CONTROL: entering task queue test\n");

        task_queue_ok = test_task_queue_ipc();

        if (!task_queue_ok) {
            microkit_dbg_puts("INFINOS|TASK_QUEUE_IPC_TEST: FAIL\n");
        }

        /* Avoid running DAG tests on potentially damaged task state. */
        if (task_queue_ok) {
            task_dag_ok = test_task_dag_ipc();
            if (!task_dag_ok) {
                microkit_dbg_puts("INFINOS|TASK_DAG_IPC_TEST: FAIL\n");
            }
        } else {
            microkit_dbg_puts(
                "INFINOS|TASK_DAG_IPC_TEST: SKIP: task queue failed\n");
        }
    } else {
        microkit_dbg_puts(
            "INFINOS|TASK_QUEUE_IPC_TEST: SKIP: object store failed\n");
        microkit_dbg_puts(
            "INFINOS|TASK_DAG_IPC_TEST: SKIP: object store failed\n");
    }

    int all_ok = ipc_ok && object_store_ok && storage_ok &&
                 filesystem_ok && task_queue_ok && task_dag_ok;

    uart_puts("\033[2J\033[H");
    uart_puts("\r\n");
    uart_puts("  ========================================\r\n");
    uart_puts("  |                                      |\r\n");
    uart_puts("  |             I N F I N O S            |\r\n");
    uart_puts("  |       A Secure Modular Operating OS  |\r\n");
    uart_puts("  |                                      |\r\n");
    uart_puts("  ========================================\r\n");
    uart_puts("\r\n");
    uart_puts("  INFINOS       AArch64\r\n");
    uart_puts("  PLATFORM      QEMU virt\r\n");
    uart_puts("  FRAMEWORK     Microkit 2.4.0\r\n");
    uart_puts("\r\n");

    uart_puts(ipc_ok ?
        "  [OK] IPC protocol tests\r\n" :
        "  [FAIL] IPC protocol tests\r\n");

    uart_puts(object_store_ok ?
        "  [OK] Object Store and Monitor\r\n" :
        "  [FAIL] Object Store and Monitor\r\n");

    uart_puts(storage_ok ?
        "  [OK] Storage initialization\r\n" :
        "  [FAIL] Storage initialization\r\n");

    if (storage_ok) {
        uart_puts(filesystem_ok ?
            "  [OK] Filesystem integration\r\n" :
            "  [FAIL] Filesystem integration\r\n");
    } else {
        uart_puts("  [SKIP] Filesystem integration\r\n");
    }

    if (object_store_ok) {
        uart_puts(task_queue_ok ?
            "  [OK] Task Queue tests\r\n" :
            "  [FAIL] Task Queue tests\r\n");

        if (task_queue_ok) {
            uart_puts(task_dag_ok ?
                "  [OK] Task DAG tests\r\n" :
                "  [FAIL] Task DAG tests\r\n");
        } else {
            uart_puts("  [SKIP] Task DAG tests\r\n");
        }
    } else {
        uart_puts("  [SKIP] Task Queue tests\r\n");
        uart_puts("  [SKIP] Task DAG tests\r\n");
    }

    uart_puts("\r\n");
    uart_puts("  INFINOS|UART: ready\r\n");

    if (recovery_pending || !recovery_status_ok) {
        recovery_prompt_active = 1;
        recovery_format_armed = 0;
        uart_puts("  STORAGE RECOVERY REQUIRED.\r\n");

        if (recovery_format_allowed) {
            uart_puts(
                "  P: preserve disk; W then Y: erase and recover disk.\r\n");
        } else {
            uart_puts(
                "  Disk formatting unavailable; only P (preserve) is allowed.\r\n");
        }

        microkit_dbg_puts("INFINOS|CONTROL: RECOVERY REQUIRED\n");
        ramfb_recovery_screen();

        if (recovery_format_allowed) {
            uart_puts(
                "\r\nPress P to preserve or W to begin disk recovery: ");
        } else {
            uart_puts("\r\nPress P to preserve disk and continue: ");
        }
    } else {
        if (all_ok) {
            uart_puts("  InfinOS ready. Type 'help' for commands.\r\n");
            microkit_dbg_puts("INFINOS|CONTROL: READY\n");
        } else {
            uart_puts(
                "  InfinOS DEGRADED. Some services or tests failed.\r\n");
            uart_puts(
                "  Console remains available. Type 'help' for commands.\r\n");
            microkit_dbg_puts("INFINOS|CONTROL: DEGRADED\n");
        }

        ramfb_console_ready_screen();
        uart_puts("\r\ninfinos> ");
    }
}

void notified(microkit_channel ch)
{
    if (ch == 7U) {
        *rtc_reg(RTC_ICR) = 1U;

        if (top_active) {
            *rtc_reg(RTC_MR) = *rtc_reg(RTC_DR) + 1U;
            top_refresh();
        }

        microkit_irq_ack(ch);
        return;
    }

    if (ch == 5U) {
        virtio_keyboard_irq();
        return;
    }

    if (ch == INFINOS_WASM_CONTROL_NOTIFY_CHANNEL) {
        wasm_staging_busy = 0;
        microkit_dbg_puts(
            "INFINOS|CONTROL: WASM staging released\n");
        return;
    }

    if (ch != 4U) {
        microkit_dbg_puts("INFINOS|CONTROL: unexpected notification\n");
        return;
    }

    while ((*uart_reg(UART_FR) & UART_FR_RXFE) == 0U) {
        char c = (char)(*uart_reg(UART_DR) & 0xFFU);

        if (uart_upload_active) {
            FILESYSTEM_CONTROL_STAGING[
                uart_upload_path_length + uart_upload_received
            ] = (uint8_t)c;

            uart_upload_received++;

            if (uart_upload_received == uart_upload_size) {
                uart_upload_active = 0;
                uart_puts("UPLOAD RX COMPLETE\r\n");

                (void)command_fs_write_buffer(
                    uart_upload_path_length,
                    uart_upload_size,
                    0);

                uart_puts("UPLOAD WRITE RETURNED\r\n");
                uart_puts("UPLOAD DONE\r\ninfinos> ");
            }

            continue;
        }

        if (recovery_prompt_active) {
            recovery_handle_key(c);
            continue;
        }

        if (editor.active) {
            editor_handle_key(c);
            continue;
        }

        if (c == '\r' || c == '\n') {
            uart_puts("\r\n");
            uart_input[uart_input_length] = '\0';
            command_dispatch(uart_input, 0);
            uart_input_length = 0U;

            if (!uart_upload_active)
                uart_puts("infinos> ");
        } else if (c == 8 || c == 127) {
            if (uart_input_length > 0U) {
                uart_input_length--;
                uart_puts("\b \b");
            }
        } else if (c >= 32 && c <= 126 &&
                   uart_input_length < UART_INPUT_SIZE - 1U) {
            uart_input[uart_input_length++] = c;
            uart_putc(c);
        }
    }

    *uart_reg(UART_ICR) = UART_INT_RX | UART_INT_RT;
    microkit_irq_ack(ch);
}
