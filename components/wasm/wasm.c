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

#include "guest_module.h"

static int32_t native_object_get(wasm_exec_env_t exec_env,
                                 uint32_t id_offset,
                                 uint32_t destination_offset,
                                 uint32_t capacity,
                                 uint32_t size_offset)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    microkit_dbg_puts("INFINOS|WASM: object_get entered\n");

    microkit_dbg_puts("INFINOS|WASM: guest offsets: ");
    microkit_dbg_put32(id_offset);
    microkit_dbg_puts(" ");
    microkit_dbg_put32(destination_offset);
    microkit_dbg_puts(" ");
    microkit_dbg_put32(capacity);
    microkit_dbg_puts(" ");
    microkit_dbg_put32(size_offset);
    microkit_dbg_puts("\n");

    if (capacity == 0 || capacity > INFINOS_WASM_CONTROL_MAX_TRANSFER) {
        microkit_dbg_puts("INFINOS|WASM: invalid capacity\n");
        return -1;
    }
    if (!wasm_runtime_validate_app_addr(
            inst, id_offset, INFINOS_WASM_CONTROL_ID_SIZE)) {
        microkit_dbg_puts("INFINOS|WASM: ID bounds check failed\n");
        return -1;
    }
    if (!wasm_runtime_validate_app_addr(
            inst, destination_offset, capacity)) {
        microkit_dbg_puts("INFINOS|WASM: destination bounds check failed\n");
        return -1;
    }
    if (!wasm_runtime_validate_app_addr(inst, size_offset, sizeof(uint32_t))) {
        microkit_dbg_puts("INFINOS|WASM: size bounds check failed\n");
        return -1;
    }
    microkit_dbg_puts("INFINOS|WASM: guest bounds checks passed\n");

    const uint8_t *id =
        wasm_runtime_addr_app_to_native(inst, id_offset);
    uint8_t *destination =
        wasm_runtime_addr_app_to_native(inst, destination_offset);
    uint8_t *size_bytes =
        wasm_runtime_addr_app_to_native(inst, size_offset);

    microkit_dbg_puts("INFINOS|WASM: guest addresses converted\n");
    for (size_t i = 0; i < sizeof(uint32_t); i++) size_bytes[i] = 0;
    microkit_dbg_puts("INFINOS|WASM: size output cleared\n");

    microkit_mr_set(0, INFINOS_WASM_CONTROL_PROTOCOL_VERSION);
    microkit_mr_set(1, INFINOS_WASM_CONTROL_OP_OBJECT_GET);

    for (size_t word = 0; word < INFINOS_WASM_CONTROL_ID_WORDS; word++) {
        uint64_t value = 0;
        for (size_t byte = 0; byte < 8U; byte++) {
            value |= (uint64_t)id[word * 8U + byte] << (byte * 8U);
        }
        microkit_mr_set((seL4_Uint8)(word + 2U), value);
    }

    microkit_mr_set(6, capacity);

    microkit_dbg_puts("INFINOS|WASM: calling Control\n");
    microkit_msginfo response = microkit_ppcall(
        INFINOS_WASM_CONTROL_CALL_CHANNEL,
        microkit_msginfo_new(INFINOS_WASM_CONTROL_MSG,
                             INFINOS_WASM_CONTROL_REQUEST_WORDS));

    microkit_dbg_puts("INFINOS|WASM: Control returned\n");
    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) !=
            INFINOS_WASM_CONTROL_RESPONSE_WORDS) {
        return -3;
    }

    microkit_dbg_puts("INFINOS|WASM: response shape valid\n");
    uint64_t status = microkit_mr_get(0);
    uint64_t object_size = microkit_mr_get(1);

    microkit_dbg_puts("INFINOS|WASM: response status = ");
    microkit_dbg_put32((uint32_t)status);
    microkit_dbg_puts("\n");
    if (status != INFINOS_WASM_CONTROL_STATUS_OK) {
        return status == INFINOS_WASM_CONTROL_STATUS_DENIED ? -4 :
               status == INFINOS_WASM_CONTROL_STATUS_CAPACITY ? -5 : -2;
    }

    if (object_size > capacity ||
        object_size > INFINOS_WASM_CONTROL_MAX_TRANSFER) {
        return -5;
    }

    microkit_dbg_puts("INFINOS|WASM: response size valid\n");
    microkit_dbg_puts("INFINOS|WASM: accessing shared staging\n");
    const uint8_t *staging =
        (const uint8_t *)(uintptr_t)INFINOS_WASM_CONTROL_STAGING_ADDRESS;

    for (uint32_t i = 0; i < (uint32_t)object_size; i++) {
        destination[i] = staging[i];
    }

    microkit_dbg_puts("INFINOS|WASM: payload copied\n");
    for (size_t i = 0; i < sizeof(uint32_t); i++)
        size_bytes[i] = (uint8_t)(object_size >> (i * 8U));
    microkit_dbg_puts("INFINOS|WASM: size output written\n");
    return 0;
}

static NativeSymbol native_symbols[] = {
    { "object_get", native_object_get, "(iiii)i", NULL }
};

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

    init_args.mem_alloc_type = Alloc_With_Pool;
    init_args.mem_alloc_option.pool.heap_buf =
        (void *)(uintptr_t)WASM_HEAP_BASE;
    init_args.mem_alloc_option.pool.heap_size = WASM_HEAP_SIZE;
    init_args.running_mode = Mode_Interp;

    if (!wasm_runtime_full_init(&init_args)) {
        microkit_dbg_puts("INFINOS|WASM: runtime initialization failed\n");
        return;
    }


    if (!wasm_runtime_register_natives(
            "infinos", native_symbols,
            sizeof(native_symbols) / sizeof(native_symbols[0]))) {
        microkit_dbg_puts("INFINOS|WASM: native API registration failed\n");
        goto cleanup;
    }


    module = wasm_runtime_load(
        guest_module, guest_module_len,
        error_buf, sizeof(error_buf));

    if (module == NULL) {
        microkit_dbg_puts("INFINOS|WASM: module load failed: ");
        microkit_dbg_puts(error_buf);
        microkit_dbg_puts("\n");
        goto cleanup;
    }


    module_inst = wasm_runtime_instantiate(
        module, WASM_STACK_SIZE, WASM_MODULE_HEAP_SIZE,
        error_buf, sizeof(error_buf));

    if (module_inst == NULL) {
        microkit_dbg_puts("INFINOS|WASM: instantiate failed: ");
        microkit_dbg_puts(error_buf);
        microkit_dbg_puts("\n");
        goto cleanup;
    }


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


    if ((uintptr_t)memory_base != WASM_LINEAR_BASE) {
        microkit_dbg_puts("INFINOS|WASM: unexpected linear memory base\n");
        microkit_dbg_put32((uint32_t)(uintptr_t)memory_base);
        microkit_dbg_puts("\n");
        goto cleanup;
    }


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

    wasm_runtime_clear_exception(module_inst);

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

    if (result[0] != 42) {
        microkit_dbg_puts("INFINOS|WASM: guest object_get verification failed\n");
        goto cleanup;
    }

    microkit_dbg_puts(
        "INFINOS|WASM: guest object_get and payload verification passed\n");
    microkit_dbg_puts("INFINOS|WASM: execution returned ");
    microkit_dbg_put32(result[0]);
    microkit_dbg_puts("\n");


    function = wasm_runtime_lookup_function(
        module_inst, "run_bad_id_offset");

    if (function == NULL) {
        microkit_dbg_puts("INFINOS|WASM: bad ID test export missing\n");
        goto cleanup;
    }

    wasm_runtime_clear_exception(module_inst);

    if (wasm_runtime_call_wasm(exec_env, function, 0, result)) {
        microkit_dbg_puts("INFINOS|WASM: invalid ID offset accepted\n");
        goto cleanup;
    }

    const char *exception = wasm_runtime_get_exception(module_inst);
    const char expected[] = "Exception: out of bounds memory access";
    uint32_t i = 0;
    while (expected[i] != '\0' &&
           exception != NULL && exception[i] == expected[i])
        i++;
    if (expected[i] != '\0' ||
        exception == NULL || exception[i] != '\0') {
        microkit_dbg_puts("INFINOS|WASM: actual exception: ");
        if (exception != NULL) {
            microkit_dbg_puts(exception);
        } else {
            microkit_dbg_puts("(null)");
        }
        microkit_dbg_puts("\n");
        microkit_dbg_puts("INFINOS|WASM: unexpected invalid ID exception\n");
        goto cleanup;
    }

    microkit_dbg_puts("INFINOS|WASM: invalid ID offset rejected\n");
    wasm_runtime_clear_exception(module_inst);

cleanup:
    if (exec_env != NULL) {
        wasm_runtime_destroy_exec_env(exec_env);
    }

    if (module_inst != NULL) {
        wasm_runtime_deinstantiate(module_inst);
    }

    if (module != NULL) {
        wasm_runtime_unload(module);
    }

    wasm_runtime_destroy();

    microkit_dbg_puts("\r\ninfinos> ");
}

void notified(microkit_channel ch)
{
    (void)ch;
}
