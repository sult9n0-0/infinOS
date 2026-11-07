#include <microkit.h>
#include "task_protocol.h"
#include "task_validation.h"

microkit_msginfo protected(microkit_channel ch __attribute__((unused)),
                           microkit_msginfo msginfo)
{
    seL4_Word label = microkit_msginfo_get_label(msginfo);
    seL4_Word count = microkit_msginfo_get_count(msginfo);

    seL4_Word task = microkit_mr_get(0);
    seL4_Word payload = microkit_mr_get(1);

    uint32_t status = infinos_validate_task(
        (uint32_t)label, (uint32_t)count,
        (uint32_t)task, (uint32_t)payload);

    if (status != INFINOS_STATUS_OK) {
        microkit_mr_set(0, status);
        return microkit_msginfo_new(0, 1);
    }

    microkit_dbg_puts("INFINOS|WORKER: authorized task received\n");
    microkit_mr_set(0, INFINOS_STATUS_OK);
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
