#include <microkit.h>
#include <stdint.h>

static uint64_t read_physical_counter(void)
{
    uint64_t value;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value));
    return value;
}

void init(void)
{
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    uint64_t before = read_physical_counter();
    for (volatile uint32_t i = 0; i < 10000U; i++) {
    }
    uint64_t after = read_physical_counter();

    microkit_dbg_puts("INFINOS|MONITOR: started\n");
    microkit_dbg_puts("INFINOS|MONITOR: counter frequency read\n");
    microkit_dbg_put32((uint32_t)frequency);

    if (after > before) {
        microkit_dbg_puts("INFINOS|MONITOR: physical counter accessible\n");
    } else {
        microkit_dbg_puts("INFINOS|MONITOR: physical counter test failed\n");
    }
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|MONITOR: event received\n");
}
