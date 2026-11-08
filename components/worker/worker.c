#include <microkit.h>
#include "task_protocol.h"
#include "task_validation.h"

microkit_msginfo protected(microkit_channel ch __attribute__((unused)),
                           microkit_msginfo msginfo)
{
    seL4_Word label = microkit_msginfo_get_label(msginfo);
    seL4_Word count = microkit_msginfo_get_count(msginfo);

    /*
     * Validate message metadata before accessing message registers.
     */
    if (label != INFINOS_MSG_TASK ||
        count != INFINOS_MSG_WORDS ||
        count > INFINOS_IPC_MAX_WORDS) {
        const infinos_task_response_t result = {
            .status = INFINOS_STATUS_INVALID
        };
        microkit_mr_set(0, result.status);
        return microkit_msginfo_new(0, 1);
    }

    const infinos_task_request_t task = {
        .version = (uint32_t)microkit_mr_get(0),
        .task_id = (uint32_t)microkit_mr_get(1),
        .payload = (uint32_t)microkit_mr_get(2)
    };

    infinos_status_t status = infinos_validate_task(
        task.version,
        (uint32_t)label,
        (uint32_t)count,
        task.task_id,
        task.payload
    );

    const infinos_task_response_t result = {
        .status = status
    };

    if (result.status != INFINOS_STATUS_OK) {
        microkit_mr_set(0, result.status);
        return microkit_msginfo_new(0, 1);
    }

    microkit_dbg_puts("INFINOS|WORKER: authorized task received\n");
    microkit_mr_set(0, result.status);
    return microkit_msginfo_new(0, 1);
}

void init(void)
{
    microkit_dbg_puts("INFINOS|WORKER: passive server ready\n");
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|WORKER: unexpected notification\n");
}
