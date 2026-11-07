#include <microkit.h>
#include "task_protocol.h"

void init(void)
{
    microkit_dbg_puts("INFINOS|CONTROL: started\n");

    microkit_msginfo request =
        microkit_msginfo_new(INFINOS_MSG_TASK, INFINOS_MSG_WORDS);

    microkit_mr_set(0, INFINOS_TASK_ECHO);
    microkit_mr_set(1, 42);

    microkit_msginfo response = microkit_ppcall(0, request);

    if (microkit_msginfo_get_label(response) != 0 ||
        microkit_msginfo_get_count(response) != 1) {
        microkit_dbg_puts("INFINOS|CONTROL: invalid worker response\n");
        return;
    }

    if (microkit_mr_get(0) == INFINOS_STATUS_OK) {
        microkit_dbg_puts("INFINOS|CONTROL: protected call succeeded\n");
    } else {
        microkit_dbg_puts("INFINOS|CONTROL: task rejected\n");
    }
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|CONTROL: unexpected notification\n");
}
