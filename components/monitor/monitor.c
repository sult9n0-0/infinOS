#include <microkit.h>
#include <stdint.h>

#include "monitor_protocol.h"
#if defined(CONFIG_BENCHMARK_TRACK_UTILISATION)
#include <sel4/syscalls.h>
#include <sel4/functions.h>
#include <sel4/benchmark_utilisation_types.h>
#endif

typedef struct {
    uint64_t lease_id;
    uint64_t object_id[INFINOS_MONITOR_ID_WORDS];
    uint64_t expiry_ticks;
    uint32_t permissions;
    uint32_t active;
} monitor_lease_t;

static monitor_lease_t leases[INFINOS_MONITOR_MAX_LEASES];
static uint64_t next_lease_id = 1U;
static uint32_t counter_ready;
#if defined(CONFIG_BENCHMARK_TRACK_UTILISATION)
static uint32_t benchmark_ready;
static seL4_CPtr process_tcbs[INFINOS_MONITOR_PROCESS_COUNT];
#endif

static uint64_t read_physical_counter(void)
{
    uint64_t value;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value));
    return value;
}

#if defined(CONFIG_BENCHMARK_TRACK_UTILISATION)
static void debug_put_u64(const char *label, uint64_t value)
{
    microkit_dbg_puts(label);
    microkit_dbg_put32((uint32_t)(value >> 32));
    microkit_dbg_put32((uint32_t)value);
    microkit_dbg_puts("\\n");
}
#endif

static uint32_t object_id_is_zero(const uint64_t id[4])
{
    for (uint32_t i = 0; i < 4U; i++) {
        if (id[i] != 0U) {
            return 0U;
        }
    }
    return 1U;
}

static uint32_t object_ids_equal(const uint64_t a[4],
                                 const uint64_t b[4])
{
    for (uint32_t i = 0; i < 4U; i++) {
        if (a[i] != b[i]) {
            return 0U;
        }
    }
    return 1U;
}

static microkit_msginfo respond(uint32_t status)
{
    microkit_mr_set(0, status);
    return microkit_msginfo_new(0, INFINOS_MONITOR_RESPONSE_WORDS);
}

static uint32_t lease_id_in_use(uint64_t id)
{
    for (uint32_t i = 0; i < INFINOS_MONITOR_MAX_LEASES; i++) {
        if (leases[i].active && leases[i].lease_id == id) {
            return 1U;
        }
    }
    return 0U;
}

static uint64_t allocate_lease_id(void)
{
    for (uint32_t attempt = 0;
         attempt <= INFINOS_MONITOR_MAX_LEASES;
         attempt++) {
        uint64_t candidate = next_lease_id++;

        if (next_lease_id == 0U) {
            next_lease_id = 1U;
        }

        if (candidate != 0U && !lease_id_in_use(candidate)) {
            return candidate;
        }
    }

    return 0U;
}

static int32_t find_lease_slot(uint64_t now)
{
    for (uint32_t i = 0; i < INFINOS_MONITOR_MAX_LEASES; i++) {
        if (leases[i].active && now >= leases[i].expiry_ticks) {
            leases[i].active = 0U;
        }

        if (!leases[i].active) {
            return (int32_t)i;
        }
    }

    return -1;
}

static microkit_msginfo authorize(void)
{
    const uint32_t permissions = (uint32_t)microkit_mr_get(6);
    const uint64_t duration = microkit_mr_get(7);

    uint64_t object_id[4];
    for (uint32_t i = 0; i < 4U; i++) {
        object_id[i] = microkit_mr_get((seL4_Uint8)(i + 2U));
    }

    if (permissions != INFINOS_MONITOR_PERMISSION_READ ||
        duration == 0U ||
        duration > INFINOS_MONITOR_MAX_LEASE_TICKS ||
        object_id_is_zero(object_id)) {
        return respond(INFINOS_MONITOR_STATUS_INVALID);
    }

    if (!counter_ready) {
        return respond(INFINOS_MONITOR_STATUS_DENIED);
    }

    const uint64_t now = read_physical_counter();

    if (now > UINT64_MAX - duration) {
        return respond(INFINOS_MONITOR_STATUS_INVALID);
    }

    const int32_t slot = find_lease_slot(now);
    if (slot < 0) {
        return respond(INFINOS_MONITOR_STATUS_DENIED);
    }

    const uint64_t lease_id = allocate_lease_id();
    if (lease_id == 0U) {
        return respond(INFINOS_MONITOR_STATUS_DENIED);
    }

    monitor_lease_t *lease = &leases[(uint32_t)slot];

    lease->lease_id = lease_id;
    for (uint32_t i = 0; i < 4U; i++) {
        lease->object_id[i] = object_id[i];
    }
    lease->permissions = permissions;
    lease->expiry_ticks = now + duration;
    lease->active = 1U;

    microkit_mr_set(0, INFINOS_MONITOR_STATUS_OK);
    microkit_mr_set(1, lease_id);
    microkit_mr_set(2, lease->expiry_ticks);

    return microkit_msginfo_new(
        0, INFINOS_MONITOR_AUTHORIZE_RESPONSE_WORDS);
}

static microkit_msginfo process_lease_request(uint32_t revoke)
{
    const uint64_t lease_id = microkit_mr_get(2);
    uint64_t object_id[4];

    for (uint32_t i = 0; i < 4U; i++) {
        object_id[i] = microkit_mr_get((seL4_Uint8)(i + 3U));
    }

    if (lease_id == 0U || object_id_is_zero(object_id)) {
        return respond(INFINOS_MONITOR_STATUS_INVALID);
    }

    if (!counter_ready) {
        return respond(INFINOS_MONITOR_STATUS_DENIED);
    }

    const uint64_t now = read_physical_counter();

    for (uint32_t i = 0; i < INFINOS_MONITOR_MAX_LEASES; i++) {
        monitor_lease_t *lease = &leases[i];

        if (!lease->active || lease->lease_id != lease_id) {
            continue;
        }

        if (!object_ids_equal(lease->object_id, object_id)) {
            return respond(INFINOS_MONITOR_STATUS_DENIED);
        }

        if (now >= lease->expiry_ticks) {
            microkit_dbg_puts("INFINOS|MONITOR: expiring lease\n");
            lease->active = 0U;
            return respond(INFINOS_MONITOR_STATUS_EXPIRED);
        }

        if (revoke) {
            microkit_dbg_puts("INFINOS|MONITOR: revoking lease\n");
            lease->active = 0U;
        } else if ((lease->permissions &
                    INFINOS_MONITOR_PERMISSION_READ) == 0U) {
            return respond(INFINOS_MONITOR_STATUS_DENIED);
        }

        return respond(INFINOS_MONITOR_STATUS_OK);
    }

    return respond(INFINOS_MONITOR_STATUS_NOT_FOUND);
}


static microkit_msginfo process_stats(void)
{
#if defined(CONFIG_BENCHMARK_TRACK_UTILISATION)
    if (!benchmark_ready) {
        microkit_mr_set(0, INFINOS_MONITOR_STATUS_INVALID);
        return microkit_msginfo_new(0, 1);
    }

    /* Keep results locally: each benchmark syscall reuses the IPC buffer. */
    static uint32_t diagnostic_printed;
    static const char *names[INFINOS_MONITOR_PROCESS_COUNT] = {
        "control", "worker", "object_store",
        "infinfs", "wasm", "storage"
    };

    uint64_t stats[INFINOS_MONITOR_PROCESS_COUNT][4];
    uint64_t total_cycles = 0U;
    uint64_t physical_before = read_physical_counter();

    /* Stop tracking before reading the completed measurement period. */
    seL4_BenchmarkFinalizeLog();

    for (uint32_t i = 0; i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
        if (process_tcbs[i] == seL4_CapNull) {
            microkit_mr_set(0, INFINOS_MONITOR_STATUS_INVALID);
            return microkit_msginfo_new(0, 1);
        }

        seL4_BenchmarkGetThreadUtilisation(process_tcbs[i]);

        if (i == 0U) {
            total_cycles = seL4_GetIPCBuffer()->msg[BENCHMARK_TOTAL_UTILISATION];
        }

        stats[i][0] = seL4_GetIPCBuffer()->msg[BENCHMARK_TCB_UTILISATION];
        stats[i][1] = seL4_GetIPCBuffer()->msg[BENCHMARK_TCB_NUMBER_SCHEDULES];
        stats[i][2] = seL4_GetIPCBuffer()->msg[BENCHMARK_TCB_KERNEL_UTILISATION];
        stats[i][3] = seL4_GetIPCBuffer()->msg[BENCHMARK_TCB_NUMBER_KERNEL_ENTRIES];

    }

    uint64_t physical_after = read_physical_counter();

    /* Prepare all process counters for the next measurement period. */
    for (uint32_t i = 0U;
         i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
        seL4_BenchmarkResetThreadUtilisation(process_tcbs[i]);
    }

    if (seL4_BenchmarkResetLog() != seL4_NoError) {
        benchmark_ready = 0U;
        microkit_mr_set(0, INFINOS_MONITOR_STATUS_INVALID);
        return microkit_msginfo_new(0, 1);
    }

    if (!diagnostic_printed) {
        microkit_dbg_puts("MONITOR|CPU RAW COUNTERS\\n");

        for (uint32_t i = 0; i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
            microkit_dbg_puts("MONITOR|PROCESS: ");
            microkit_dbg_puts(names[i]);
            microkit_dbg_puts("\\n");

            debug_put_u64("  scheduled hi/lo: ", stats[i][0]);
            debug_put_u64("  schedules hi/lo: ", stats[i][1]);
            debug_put_u64("  kernel hi/lo: ", stats[i][2]);
            debug_put_u64("  kernel entries hi/lo: ", stats[i][3]);
        }

        debug_put_u64("MONITOR|TOTAL hi/lo: ", total_cycles);
        debug_put_u64(
            "MONITOR|PHYSICAL ELAPSED hi/lo: ",
            physical_after - physical_before);

        diagnostic_printed = 1U;
    }

    microkit_mr_set(0, INFINOS_MONITOR_STATUS_OK);

    for (uint32_t i = 0; i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
        const uint32_t base =
            1U + i * INFINOS_MONITOR_PROCESS_RECORD_WORDS;

        microkit_mr_set(base, i + 1U);

        for (uint32_t j = 0; j < 4U; j++) {
            microkit_mr_set(base + 1U + j, stats[i][j]);
        }
    }

    microkit_mr_set(
        INFINOS_MONITOR_PROCESS_TOTAL_INDEX, total_cycles);

    return microkit_msginfo_new(
        0, INFINOS_MONITOR_PROCESS_STATS_WORDS);
#else
    microkit_mr_set(0, INFINOS_MONITOR_STATUS_INVALID);
    return microkit_msginfo_new(0, 1);
#endif
}

microkit_msginfo protected(microkit_channel ch,
                           microkit_msginfo msginfo)
{
    microkit_dbg_puts("INFINOS|MONITOR: request channel = ");
    microkit_dbg_put32(ch);
    microkit_dbg_puts("\n");
    if (ch != 0U && ch != 1U && ch != 3U) {
        return respond(INFINOS_MONITOR_STATUS_DENIED);
    }

    const seL4_Word label = microkit_msginfo_get_label(msginfo);
    const seL4_Word count = microkit_msginfo_get_count(msginfo);

    if (label != INFINOS_MONITOR_MSG || count < 2U) {
        return respond(INFINOS_MONITOR_STATUS_INVALID);
    }

    if (microkit_mr_get(0) != INFINOS_MONITOR_PROTOCOL_VERSION) {
        return respond(INFINOS_MONITOR_STATUS_INVALID);
    }

    const uint32_t operation = (uint32_t)microkit_mr_get(1);

    if (operation == INFINOS_MONITOR_OP_AUTHORIZE) {
        if (ch != 0U) {
            return respond(INFINOS_MONITOR_STATUS_DENIED);
        }
        if (count != INFINOS_MONITOR_AUTHORIZE_REQUEST_WORDS) {
            return respond(INFINOS_MONITOR_STATUS_INVALID);
        }
        return authorize();
    }

    if (operation == INFINOS_MONITOR_OP_VALIDATE_LEASE) {
        if (ch != 0U &&
            ch != INFINOS_OBJECT_STORE_MONITOR_CHANNEL) {
            return respond(INFINOS_MONITOR_STATUS_DENIED);
        }
        if (count != INFINOS_MONITOR_VALIDATE_REQUEST_WORDS) {
            return respond(INFINOS_MONITOR_STATUS_INVALID);
        }
        return process_lease_request(0U);
    }

    if (operation == INFINOS_MONITOR_OP_GET_PROCESS_STATS) {
        if (ch != 0U || count != 2U) {
            return respond(INFINOS_MONITOR_STATUS_DENIED);
        }
        return process_stats();
    }

    if (operation == INFINOS_MONITOR_OP_REVOKE_LEASE) {
        if (ch != 0U) {
            return respond(INFINOS_MONITOR_STATUS_DENIED);
        }
        if (count != INFINOS_MONITOR_REVOKE_REQUEST_WORDS) {
            return respond(INFINOS_MONITOR_STATUS_INVALID);
        }
        return process_lease_request(1U);
    }

    return respond(INFINOS_MONITOR_STATUS_INVALID);
}

void init(void)
{
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));

    const uint64_t before = read_physical_counter();
    for (volatile uint32_t i = 0; i < 10000U; i++) {
    }
    const uint64_t after = read_physical_counter();

    counter_ready =
        frequency == INFINOS_MONITOR_COUNTER_HZ && after > before;

#if defined(CONFIG_BENCHMARK_TRACK_UTILISATION)
    process_tcbs[0] = microkit_cspace_root_slot_to_cptr(1U); /* control */
    process_tcbs[1] = microkit_cspace_root_slot_to_cptr(2U); /* worker */
    process_tcbs[2] = microkit_cspace_root_slot_to_cptr(3U); /* object_store */
    process_tcbs[3] = microkit_cspace_root_slot_to_cptr(4U); /* infinfs */
    process_tcbs[4] = microkit_cspace_root_slot_to_cptr(5U); /* wasm */
    process_tcbs[5] = microkit_cspace_root_slot_to_cptr(6U); /* storage */

    for (uint32_t i = 0U;
         i < INFINOS_MONITOR_PROCESS_COUNT; i++) {
        seL4_BenchmarkResetThreadUtilisation(process_tcbs[i]);
    }

    benchmark_ready =
        seL4_BenchmarkResetLog() == seL4_NoError;
#endif

    microkit_dbg_puts("INFINOS|MONITOR: started\n");
    microkit_dbg_puts("INFINOS|MONITOR: counter frequency = ");
    microkit_dbg_put32((uint32_t)frequency);
    microkit_dbg_puts("\n");

    if (counter_ready) {
        microkit_dbg_puts("INFINOS|MONITOR: lease timer ready\n");
    } else {
        microkit_dbg_puts("INFINOS|MONITOR: lease timer unavailable\n");
    }
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts("INFINOS|MONITOR: event received\n");
}
