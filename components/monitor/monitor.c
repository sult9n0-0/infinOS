#include <microkit.h>

void init(void)
{
    microkit_dbg_puts("INFINOS|MONITOR: started\n");
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|MONITOR: event received\n");
}
