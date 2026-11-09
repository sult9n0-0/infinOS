#include <microkit.h>
#include <stdint.h>
#include "wasm_export.h"
#include "wasm_control_protocol.h"

#define WASM_HEAP_BASE 0x4000000UL
#define WASM_HEAP_SIZE 0x1000000U

#define WASM_LINEAR_BASE 0x5000000UL
#define WASM_EXPECTED_PAGE_SIZE 65536U

#define WASM_STACK_SIZE (16U * 1024U)
#define WASM_MODULE_HEAP_SIZE 0U

/*
 * Module:
 *   (module
 *     (memory 1 1)
 *     (func (export "run") (result i32)
 *       i32.const 0
 *       i32.const 42
 *       i32.store
 *       i32.const 0
 *       i32.load
 *     )
 *   )
 */
static uint8_t test_module[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,

    /* Type section */
    0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f,

    /* Function section */
    0x03, 0x02, 0x01, 0x00,

    /* Memory section: minimum 1 page, maximum 1 page */
    0x05, 0x04, 0x01, 0x01, 0x01, 0x01,

    /* Export section: run */
    0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e, 0x00, 0x00,

    /* Code section */
    0x0a, 0x10, 0x01, 0x0e,
    0x00,
    0x41, 0x00,
    0x41, 0x2a,
    0x36, 0x02, 0x00,
    0x41, 0x00,
    0x28, 0x02, 0x00,
    0x0b
};


#define WASM_OBJECT_OFFSET 16U

static int test_object_store_transfer(wasm_module_inst_t module_inst,
                                      void *memory_base)
{
    static const uint8_t expected[] = {
        'I', 'n', 'f', 'i', 'n', 'O', 'S', 0,
        'i', 'm', 'm', 'u', 't', 'a', 'b', 'l', 'e'
    };

    uint8_t *staging =
        (uint8_t *)(uintptr_t)INFINOS_WASM_CONTROL_STAGING_ADDRESS;
    uint8_t *guest_memory = (uint8_t *)memory_base;

    microkit_mr_set(0, INFINOS_WASM_CONTROL_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_WASM_CONTROL_OP_FETCH_TEST_OBJECT);

    microkit_msginfo response = microkit_ppcall(
        INFINOS_WASM_CONTROL_CALL_CHANNEL,
        microkit_msginfo_new(INFINOS_WASM_CONTROL_MSG,
                             INFINOS_WASM_CONTROL_REQUEST_WORDS));

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_WASM_CONTROL_RESPONSE_WORDS ||
        microkit_mr_get(0) != INFINOS_WASM_CONTROL_STATUS_OK) {
        microkit_dbg_puts("INFINOS|WASM: Control object request failed\n");
        return 0;
    }

    uint64_t object_size = microkit_mr_get(1);

    if (object_size != sizeof(expected) ||
        object_size > INFINOS_WASM_CONTROL_STAGING_SIZE) {
        microkit_dbg_puts("INFINOS|WASM: unexpected object size\n");
        return 0;
    }

    if (!wasm_runtime_validate_app_addr(
            module_inst, WASM_OBJECT_OFFSET, (uint32_t)object_size)) {
        microkit_dbg_puts("INFINOS|WASM: object destination is invalid\n");
        return 0;
    }

    for (size_t i = 0; i < (size_t)object_size; i++) {
        guest_memory[WASM_OBJECT_OFFSET + i] = staging[i];
    }

    for (size_t i = 0; i < sizeof(expected); i++) {
        if (guest_memory[WASM_OBJECT_OFFSET + i] != expected[i]) {
            microkit_dbg_puts("INFINOS|WASM: object content mismatch\n");
            return 0;
        }
    }

    microkit_dbg_puts(
        "INFINOS|WASM: Object Store transfer verified in guest memory\n");
    return 1;
}

void init(void)
{
    RuntimeInitArgs init_args = {0};
    char error_buf[256] = {0};

    wasm_module_t module = NULL;
    wasm_module_inst_t module_inst = NULL;
    wasm_exec_env_t exec_env = NULL;
    wasm_function_inst_t function = NULL;
    wasm_memory_inst_t memory = NULL;

    uint32_t result[1] = {0};
    uint64_t pages;
    uint64_t bytes_per_page;
    void *memory_base;
    uint32_t stored_value = 0;

    init_args.mem_alloc_type = Alloc_With_Pool;
    init_args.mem_alloc_option.pool.heap_buf =
        (void *)(uintptr_t)WASM_HEAP_BASE;
    init_args.mem_alloc_option.pool.heap_size = WASM_HEAP_SIZE;
    init_args.running_mode = Mode_Interp;

    if (!wasm_runtime_full_init(&init_args)) {
        microkit_dbg_puts("INFINOS|WASM: runtime initialization failed\n");
        return;
    }

    microkit_dbg_puts("INFINOS|WASM: runtime initialized\n");

    module = wasm_runtime_load(
        test_module, (uint32_t)sizeof(test_module),
        error_buf, sizeof(error_buf));

    if (module == NULL) {
        microkit_dbg_puts("INFINOS|WASM: module load failed: ");
        microkit_dbg_puts(error_buf);
        microkit_dbg_puts("\n");
        return;
    }

    microkit_dbg_puts("INFINOS|WASM: module loaded\n");

    module_inst = wasm_runtime_instantiate(
        module, WASM_STACK_SIZE, WASM_MODULE_HEAP_SIZE,
        error_buf, sizeof(error_buf));

    if (module_inst == NULL) {
        microkit_dbg_puts("INFINOS|WASM: instantiate failed: ");
        microkit_dbg_puts(error_buf);
        microkit_dbg_puts("\n");
        wasm_runtime_unload(module);
        return;
    }

    microkit_dbg_puts("INFINOS|WASM: module instantiated\n");

    memory = wasm_runtime_get_memory(module_inst, 0);

    if (memory == NULL) {
        microkit_dbg_puts("INFINOS|WASM: linear memory not found\n");
        goto cleanup;
    }

    pages = wasm_memory_get_cur_page_count(memory);
    bytes_per_page = wasm_memory_get_bytes_per_page(memory);
    memory_base = wasm_memory_get_base_address(memory);
    microkit_dbg_puts("INFINOS|WASM: pages = ");
    microkit_dbg_put32((uint32_t)pages);
    microkit_dbg_puts("\nINFINOS|WASM: bytes per page = ");
    microkit_dbg_put32((uint32_t)bytes_per_page);
    microkit_dbg_puts("\n");

    if (pages != 1 || bytes_per_page != WASM_EXPECTED_PAGE_SIZE) {
        microkit_dbg_puts("INFINOS|WASM: unexpected memory dimensions\n");
        goto cleanup;
    }

    microkit_dbg_puts("INFINOS|WASM: one 64KiB memory page confirmed\n");

    if ((uintptr_t)memory_base != WASM_LINEAR_BASE) {
        microkit_dbg_puts("INFINOS|WASM: unexpected linear memory base\n");
        microkit_dbg_put32((uint32_t)(uintptr_t)memory_base);
        microkit_dbg_puts("\n");
        goto cleanup;
    }

    microkit_dbg_puts("INFINOS|WASM: linear memory base confirmed\n");

    if (!wasm_runtime_validate_app_addr(
            module_inst, 0, sizeof(uint32_t))) {
        microkit_dbg_puts("INFINOS|WASM: valid address rejected\n");
        goto cleanup;
    }

    if (wasm_runtime_validate_app_addr(
            module_inst, WASM_EXPECTED_PAGE_SIZE, 1)) {
        microkit_dbg_puts("INFINOS|WASM: out-of-bounds address accepted\n");
        goto cleanup;
    }

    microkit_dbg_puts("INFINOS|WASM: bounds validation passed\n");

    if (!test_object_store_transfer(module_inst, memory_base)) {
        goto cleanup;
    }
    wasm_runtime_set_exception(module_inst, NULL);

    function = wasm_runtime_lookup_function(module_inst, "run");

    if (function == NULL) {
        microkit_dbg_puts("INFINOS|WASM: export run not found\n");
        goto cleanup;
    }

    exec_env = wasm_runtime_create_exec_env(module_inst, WASM_STACK_SIZE);

    if (exec_env == NULL) {
        microkit_dbg_puts("INFINOS|WASM: exec environment creation failed\n");
        goto cleanup;
    }

    if (!wasm_runtime_call_wasm(exec_env, function, 0, result)) {
        microkit_dbg_puts("INFINOS|WASM: execution failed: ");
        microkit_dbg_puts(wasm_runtime_get_exception(module_inst));
        microkit_dbg_puts("\n");
        goto cleanup;
    }

    stored_value = ((volatile uint8_t *)memory_base)[0] | ((uint32_t)((volatile uint8_t *)memory_base)[1] << 8) | ((uint32_t)((volatile uint8_t *)memory_base)[2] << 16) | ((uint32_t)((volatile uint8_t *)memory_base)[3] << 24);

    if (result[0] != 42 || stored_value != 42) {
        microkit_dbg_puts("INFINOS|WASM: linear memory read/write failed\n");
        goto cleanup;
    }

    microkit_dbg_puts("INFINOS|WASM: guest linear memory write/read passed\n");
    microkit_dbg_puts("INFINOS|WASM: execution returned ");
    microkit_dbg_put32(result[0]);
    microkit_dbg_puts("\n");

cleanup:
    if (exec_env != NULL) {
        wasm_runtime_destroy_exec_env(exec_env);
    }

    wasm_runtime_deinstantiate(module_inst);
    wasm_runtime_unload(module);
}

void notified(microkit_channel ch)
{
    (void)ch;
}
