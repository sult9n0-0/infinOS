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

uintptr_t uart_regs;

/* Microkit-provided framebuffer and FW_CFG addresses. */
uintptr_t framebuffer_vaddr;
uintptr_t framebuffer_paddr;
uintptr_t fwcfg_dma_vaddr;
uintptr_t fwcfg_dma_paddr;
uintptr_t fwcfg_regs;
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

#define UART_IFLS 0x034
#define UART_FR_TXFF (1U << 5)
#define UART_INT_RT (1U << 6)

static volatile uint32_t *uart_reg(uint32_t offset)
{
    return (volatile uint32_t *)(uart_regs + offset);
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

static int uart_command_is(const char *command)
{
    size_t i = 0U;

    while (command[i] != '\0') {
        if (i >= uart_input_length ||
            uart_input[i] != command[i]) {
            return 0;
        }
        i++;
    }

    return i == uart_input_length;
}

static void uart_put_u64(uint64_t value)
{
    char digits[20];
    size_t length = 0U;

    do {
        digits[length++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U);

    while (length > 0U) {
        uart_putc(digits[--length]);
    }
}

static void uart_storage_command(void)
{
    microkit_mr_set(0, INFINOS_OBJECT_STORE_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_OBJECT_STORE_OP_STATS);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_OBJECT_STORE_CHANNEL,
        microkit_msginfo_new(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_STATS_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_OBJECT_STORE_STATS_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_OBJECT_STORE_STATUS_OK) {
        uart_puts("Storage statistics unavailable.\r\n");
        return;
    }

    uart_puts("INFINOS OBJECT STORAGE (IN-MEMORY)\r\n");
    uart_puts("Objects: ");
    uart_put_u64(microkit_mr_get(1));
    uart_putc('/');
    uart_put_u64(microkit_mr_get(2));
    uart_puts("\r\nPayload used: ");
    uart_put_u64(microkit_mr_get(3));
    uart_puts(" bytes\r\nPayload capacity: ");
    uart_put_u64(microkit_mr_get(4));
    uart_puts(" bytes\r\nFree object slots: ");
    uart_put_u64(microkit_mr_get(5));
    uart_puts("\r\n");
}

static void uart_memory_command(void)
{
    uart_puts("INFINOS MEMORY CONFIGURATION\r\n");
    uart_puts("WASM allocator pool: 16 MiB\r\n");
    uart_puts("WASM linear memory: 64 MiB\r\n");
    uart_puts("Object Store staging: 65536 bytes\r\n");
    uart_puts("WASM-Control staging: 65536 bytes\r\n");
    uart_puts("UART device mapping: 4096 bytes\r\n");
    uart_puts("Object Store payload capacity: 1048576 bytes\r\n");
    uart_puts("Note: configured capacities, not live RAM usage.\r\n");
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

#define WASM_CONTROL_STAGING \
    ((uint8_t *)(uintptr_t)INFINOS_WASM_CONTROL_STAGING_ADDRESS)

static uint64_t published_object_id[INFINOS_OBJECT_STORE_ID_WORDS];
static int published_object_ready;
static uint64_t published_lease_id;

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
    const infinos_object_id_t object_id, uint64_t duration_ticks)
{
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

    published_lease_id = microkit_mr_get(1);
    return published_lease_id != 0U;
}

static int monitor_authorize_published_object(uint64_t duration_ticks)
{
    infinos_object_id_t object_id;
    for (uint32_t i = 0; i < 32U; i++) {
        object_id[i] = (uint8_t)(
            published_object_id[i / 8U] >> ((i % 8U) * 8U));
    }
    return monitor_authorize_object(object_id, duration_ticks);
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
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: invalid label\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: invalid label\n");

    if (monitor_malformed_request(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_PROTOCOL_VERSION + 1U,
            INFINOS_MONITOR_OP_VALIDATE_LEASE,
            INFINOS_MONITOR_VALIDATE_REQUEST_WORDS) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: invalid version\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: invalid version\n");

    if (monitor_malformed_request(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_PROTOCOL_VERSION,
            99U,
            INFINOS_MONITOR_VALIDATE_REQUEST_WORDS) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: invalid operation\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: invalid operation\n");

    if (monitor_malformed_request(
            INFINOS_MONITOR_MSG,
            INFINOS_MONITOR_PROTOCOL_VERSION,
            INFINOS_MONITOR_OP_VALIDATE_LEASE,
            INFINOS_MONITOR_VALIDATE_REQUEST_WORDS - 1U) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: short request\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: short request\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG + 1U,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT, 3U, 16U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: invalid label\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: invalid label\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION + 1U,
            INFINOS_OBJECT_STORE_OP_PUT, 3U, 16U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: invalid version\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: invalid version\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS - 1U, 16U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: short PUT\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: short PUT\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_GET,
            INFINOS_OBJECT_STORE_GET_REQUEST_WORDS - 1U, 0U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: short GET\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: short GET\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS,
            INFINOS_OBJECT_STORE_STAGING_SIZE + 1U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: oversized PUT\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: oversized PUT\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            99U, 2U, 0U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: unknown operation\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: unknown operation\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG + 1U,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT, 3U, 16U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: invalid label\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: invalid label\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION + 1U,
            INFINOS_OBJECT_STORE_OP_PUT, 3U, 16U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: invalid version\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: invalid version\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS - 1U, 16U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: short PUT\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: short PUT\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_GET,
            INFINOS_OBJECT_STORE_GET_REQUEST_WORDS - 1U, 0U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: short GET\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: short GET\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            INFINOS_OBJECT_STORE_OP_PUT,
            INFINOS_OBJECT_STORE_PUT_REQUEST_WORDS,
            INFINOS_OBJECT_STORE_STAGING_SIZE + 1U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: oversized PUT\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: oversized PUT\n");

    if (!object_store_expect_invalid(
            INFINOS_OBJECT_STORE_MSG,
            INFINOS_OBJECT_STORE_PROTOCOL_VERSION,
            99U, 2U, 0U)) {
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: FAIL: unknown operation\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: unknown operation\n");

    static const uint8_t sample[] = {
        'I', 'n', 'f', 'i', 'n', 'O', 'S', 0,
        'i', 'm', 'm', 'u', 't', 'a', 'b', 'l', 'e'
    };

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
        return 0;
    }

    for (size_t i = 0; i < INFINOS_OBJECT_STORE_ID_WORDS; i++) {
        published_object_id[i] =
            microkit_mr_get((seL4_Uint8)(i + 1U));
    }


    published_object_ready = 1;

    const uint64_t zero_object_id[4] = {0U, 0U, 0U, 0U};

    if (monitor_authorize_raw(
            published_object_id, 0U,
            INFINOS_MONITOR_COUNTER_HZ) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: invalid permissions\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: invalid permissions\n");

    if (monitor_authorize_raw(
            zero_object_id, INFINOS_MONITOR_PERMISSION_READ,
            INFINOS_MONITOR_COUNTER_HZ) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: zero object ID\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: zero object ID\n");

    if (monitor_authorize_raw(
            published_object_id, INFINOS_MONITOR_PERMISSION_READ,
            0U) != INFINOS_MONITOR_STATUS_INVALID) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: zero duration\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: zero duration\n");

    if (monitor_authorize_raw(
            published_object_id, INFINOS_MONITOR_PERMISSION_READ,
            INFINOS_MONITOR_MAX_LEASE_TICKS + 1U) !=
        INFINOS_MONITOR_STATUS_INVALID) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: excessive duration\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: excessive duration\n");

    uint64_t capacity_lease_ids[INFINOS_MONITOR_MAX_LEASES];
    for (uint32_t i = 0; i < INFINOS_MONITOR_MAX_LEASES; i++) {
        if (monitor_authorize_capture(
                published_object_id, &capacity_lease_ids[i]) !=
                INFINOS_MONITOR_STATUS_OK ||
            capacity_lease_ids[i] == 0U) {
            microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: fill lease table\n");
            return 0;
        }
    }

    if (monitor_authorize_capture(published_object_id, NULL) !=
        INFINOS_MONITOR_STATUS_DENIED) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: lease table capacity\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: lease table capacity\n");

    if (monitor_revoke_raw(capacity_lease_ids[0], published_object_id) !=
        INFINOS_MONITOR_STATUS_OK) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: capacity revoke\n");
        return 0;
    }

    uint64_t replacement_lease_id = 0U;
    if (monitor_authorize_capture(
            published_object_id, &replacement_lease_id) !=
            INFINOS_MONITOR_STATUS_OK ||
        replacement_lease_id == 0U) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: capacity slot reuse\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: revoked slot reused\n");

    for (uint32_t i = 1; i < INFINOS_MONITOR_MAX_LEASES; i++) {
        if (monitor_revoke_raw(capacity_lease_ids[i], published_object_id) !=
            INFINOS_MONITOR_STATUS_OK) {
            microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: capacity cleanup\n");
            return 0;
        }
    }
    if (monitor_revoke_raw(replacement_lease_id, published_object_id) !=
        INFINOS_MONITOR_STATUS_OK) {
        microkit_dbg_puts("INFINOS|MONITOR_TEST: FAIL: replacement cleanup\n");
        return 0;
    }

    microkit_dbg_puts("INFINOS|MONITOR_TEST: PASS: capacity cleanup\n");

    if (!monitor_authorize_published_object(INFINOS_MONITOR_COUNTER_HZ * 5U)) {
        microkit_dbg_puts(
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
        microkit_dbg_puts(
            "INFINOS|MONITOR_TEST: FAIL: object mismatch denial\n");
        return 0;
    }

    microkit_dbg_puts(
        "INFINOS|MONITOR_TEST: PASS: object mismatch denied\n");

    if (monitor_validate(published_object_id) !=
        INFINOS_MONITOR_STATUS_OK) {
        microkit_dbg_puts(
            "INFINOS|MONITOR_TEST: FAIL: valid lease\n");
        return 0;
    }

    microkit_dbg_puts(
        "INFINOS|MONITOR_TEST: PASS: valid lease\n");

    uint64_t revoked_lease_id = published_lease_id;

    if (monitor_revoke(published_object_id) !=
        INFINOS_MONITOR_STATUS_OK ||
        monitor_validate(published_object_id) !=
            INFINOS_MONITOR_STATUS_NOT_FOUND) {
        microkit_dbg_puts(
            "INFINOS|MONITOR_TEST: FAIL: lease revocation\n");
        return 0;
    }

    microkit_dbg_puts(
        "INFINOS|MONITOR_TEST: PASS: lease revoked\n");

    if (!object_store_expect_denied(
            revoked_lease_id, published_object_id, sizeof(sample))) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: revoked lease denial\n");
        return 0;
    }
    microkit_dbg_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: revoked lease denied; staging unchanged\n");

    if (!monitor_authorize_published_object(INFINOS_MONITOR_COUNTER_HZ * 5U)) {
        microkit_dbg_puts(
            "INFINOS|MONITOR_TEST: FAIL: reauthorize after revoke\n");
        return 0;
    }

    if (!monitor_authorize_published_object(INFINOS_MONITOR_COUNTER_HZ)) {
        microkit_dbg_puts(
            "INFINOS|MONITOR_TEST: FAIL: short lease authorization\n");
        return 0;
    }

    uint64_t expired_lease_id = published_lease_id;
    microkit_dbg_puts("INFINOS|MONITOR_TEST: waiting for expiry\n");
    wait_monitor_ticks(INFINOS_MONITOR_COUNTER_HZ + 1000U);
    microkit_dbg_puts("INFINOS|MONITOR_TEST: expiry wait finished\n");

    if (monitor_validate(published_object_id) !=
        INFINOS_MONITOR_STATUS_EXPIRED) {
        microkit_dbg_puts(
            "INFINOS|MONITOR_TEST: FAIL: lease expiry\n");
        return 0;
    }

    microkit_dbg_puts(
        "INFINOS|MONITOR_TEST: PASS: lease expired\n");

    if (!object_store_expect_denied(
            expired_lease_id, published_object_id, sizeof(sample))) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: expired lease denial\n");
        return 0;
    }
    microkit_dbg_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: expired lease denied; staging unchanged\n");

    microkit_dbg_puts("INFINOS|MONITOR_TEST: renewing after expiry\n");
    if (!monitor_authorize_published_object(
            INFINOS_MONITOR_COUNTER_HZ * 5U)) {
        microkit_dbg_puts(
            "INFINOS|MONITOR_TEST: FAIL: renew after expiry\n");
        return 0;
    }
    microkit_dbg_puts("INFINOS|MONITOR_TEST: renewal completed\n");

    if (!object_store_expect_denied(
            0U, published_object_id, sizeof(sample))) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: zero lease denial\n");
        return 0;
    }
    microkit_dbg_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: zero lease denied; staging unchanged\n");

    uint64_t forged_lease_id =
        published_lease_id == 1U ? 2U : published_lease_id ^ 1U;

    if (!object_store_expect_denied(
            forged_lease_id, published_object_id, sizeof(sample))) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: forged lease denial\n");
        return 0;
    }
    microkit_dbg_puts(
        "INFINOS|OBJECT_STORE_TEST: PASS: forged lease denied; staging unchanged\n");

    microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: PASS: zero and forged lease denied\n");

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
        microkit_dbg_puts("INFINOS|OBJECT_STORE_TEST: GET response label/count/status/size = ");
        microkit_dbg_put32(microkit_msginfo_get_label(get_response));
        microkit_dbg_put32(microkit_msginfo_get_count(get_response));
        microkit_dbg_put32((uint32_t)microkit_mr_get(0));
        microkit_dbg_put32((uint32_t)microkit_mr_get(1));
        return 0;
    }

    for (size_t i = 0; i < sizeof(sample); i++) {
        if (OBJECT_STORE_STAGING[i] != sample[i]) {
            return 0;
        }
    }

    if (!monitor_authorize_published_object(INFINOS_MONITOR_MAX_LEASE_TICKS)) return 0;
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

#define CHECK_IPC(name, label, count, version, task, payload, expected) \
    do { \
        if (check_worker_request(label, count, version, task, payload, \
                                 expected)) { \
            ipc_tests_passed++; \
        } else { \
            microkit_dbg_puts("INFINOS|IPC_TEST: FAIL: " name "\n"); \
            return; \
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
#define FWCFG_DMA_BUFFER_SIZE   0xF00U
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

static void ramfb_test_pattern(void)
{
    ramfb_fill_rect(0U, 0U, 1024U, 768U, 0x00101828U);

    ramfb_fill_rect(0U, 0U, 512U, 384U, 0x00FF0000U);
    ramfb_fill_rect(512U, 0U, 512U, 384U, 0x0000FF00U);
    ramfb_fill_rect(0U, 384U, 512U, 384U, 0x000000FFU);
    ramfb_fill_rect(512U, 384U, 512U, 384U, 0x00FFFFFFU);

    __asm__ volatile("dsb sy" ::: "memory");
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
                ramfb_test_pattern();
                uart_puts("  [OK] RAMFB test pattern drawn\r\n");
            } else {
                uart_puts("  [FAIL] RAMFB configuration\r\n");
            }
            return;
        }
    }

    uart_puts("  [FAIL] RAMFB entry not found\r\n");
}

void init(void)
{
    microkit_dbg_puts("INFINOS|CONTROL: started\n");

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

    if (test_object_store()) {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE_TEST: PASS: publish/get round-trip\n");
    } else {
        microkit_dbg_puts(
            "INFINOS|OBJECT_STORE_TEST: FAIL: publish/get round-trip\n");
        return;
    }

    microkit_dbg_puts("INFINOS|CONTROL: entering task queue test\n");
    if (!test_task_queue_ipc()) {
        microkit_dbg_puts("INFINOS|TASK_QUEUE_IPC_TEST: FAIL\n");
        return;
    }

    if (!test_task_dag_ipc()) {
        microkit_dbg_puts("INFINOS|TASK_DAG_IPC_TEST: FAIL\n");
        return;
    }

    if (ipc_tests_passed == 7U) {
        microkit_dbg_puts("INFINOS|IPC_TEST: PASS: 7 checks\n");
    } else {
        microkit_dbg_puts("INFINOS|IPC_TEST: FAIL: check count\n");
        return;
    }

    uart_init();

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

    uart_puts("\r\n");
    uart_puts("  [OK] Control IPC tests\r\n");
    uart_puts("  [OK] Object Store round-trip\r\n");
    uart_puts("  [OK] Task Queue tests\r\n");
    uart_puts("  [OK] Task DAG tests\r\n");
    uart_puts("\r\n");
    uart_puts("  INFINOS|UART: ready\r\n");
    uart_puts("\r\n");
    uart_puts("  InfinOS ready. Type 'help' for commands.\r\n");
    uart_puts("\r\ninfinos> ");

    uart_puts("\r\n--- FW_CFG diagnostic ---\r\n");
    if (fwcfg_probe()) {
        fwcfg_ramfb_directory_probe();
    }
    uart_puts("--- End FW_CFG diagnostic ---\r\n");
    uart_puts("infinos> ");
}

void notified(microkit_channel ch)
{
    if (ch != 4U) {
        microkit_dbg_puts("INFINOS|CONTROL: unexpected notification\n");
        return;
    }

    while ((*uart_reg(UART_FR) & UART_FR_RXFE) == 0U) {
        char c = (char)(*uart_reg(UART_DR) & 0xFFU);

        if (c == '\r' || c == '\n') {
            uart_puts("\r\n");
            uart_input[uart_input_length] = '\0';
            if (uart_command_is("help")) {
                uart_puts("Commands: help, ps, sysinfo, mem, storage, version, shutdown, exit\r\n");
            } else if (uart_command_is("ps")) {
                uart_puts("INFINOS|PROTECTION DOMAINS\r\n");
                uart_puts("NAME             TYPE\r\n");
                uart_puts("control          CONTROL\r\n");
                uart_puts("worker           SERVICE\r\n");
                uart_puts("object_store     SERVICE\r\n");
                uart_puts("monitor          SECURITY\r\n");
                uart_puts("observer         SERVICE\r\n");
                uart_puts("wasm             RUNTIME\r\n");
            } else if (uart_command_is("mem")) {
                uart_memory_command();
            } else if (uart_command_is("storage")) {
                uart_storage_command();
            } else if (uart_command_is("sysinfo")) {
                uart_puts("INFINOS SYSTEM INFORMATION\r\n");
                uart_puts("System: InfinOS\r\n");
                uart_puts("Architecture: AArch64\r\n");
                uart_puts("Platform: QEMU virt\r\n");
                uart_puts("Framework: Microkit 2.4.0\r\n");
                uart_puts("Runtime: WebAssembly (WASM)\r\n");
                uart_puts("Protection domains: 6\r\n");
            } else if (uart_command_is("version")) {
                uart_puts("InfinOS development build\r\n");
                uart_puts("Architecture: AArch64\r\n");
            } else if (uart_command_is("shutdown") ||
                       uart_command_is("exit")) {
                uart_puts("INFINOS|SHUTDOWN_REQUEST\r\n");
            } else if (uart_input_length != 0U) {
                uart_puts("Unknown command. Type help.\r\n");
            }
            uart_input_length = 0U;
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
