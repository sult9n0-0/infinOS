#include <microkit.h>
#include <stdint.h>
#include "wasm_export.h"

#define WASM_HEAP_BASE 0x4000000UL
#define WASM_HEAP_SIZE 0x1000000U

#define WASM_STACK_SIZE (16U * 1024U)
#define WASM_MODULE_HEAP_SIZE (16U * 1024U)

/* Minimal WASM module:
 *   export function run() -> i32
 *   return 42
 *
 * Writable because WAMR may modify the module buffer.
 */
static uint8_t test_module[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f,
    0x03, 0x02, 0x01, 0x00,
    0x07, 0x07, 0x01, 0x03, 0x72, 0x75, 0x6e, 0x00, 0x00,
    0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x2a, 0x0b
};

void init(void)
{
    RuntimeInitArgs init_args = {0};
    char error_buf[256] = {0};

    wasm_module_t module = NULL;
    wasm_module_inst_t module_inst = NULL;
    wasm_exec_env_t exec_env = NULL;
    wasm_function_inst_t function = NULL;

    uint32_t result[1] = {0};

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

    microkit_dbg_puts("INFINOS|WASM: execution succeeded; run() returned ");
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
