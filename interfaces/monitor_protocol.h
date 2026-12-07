#ifndef INFINOS_MONITOR_PROTOCOL_H
#define INFINOS_MONITOR_PROTOCOL_H

#include <stdint.h>

#define INFINOS_MONITOR_CHANNEL 3U
#define INFINOS_OBJECT_STORE_MONITOR_CHANNEL 1U
#define INFINOS_MONITOR_MSG 4U
#define INFINOS_MONITOR_PROTOCOL_VERSION 1U

#define INFINOS_MONITOR_OP_AUTHORIZE 1U
#define INFINOS_MONITOR_OP_VALIDATE_LEASE 2U
#define INFINOS_MONITOR_OP_REVOKE_LEASE 3U
#define INFINOS_MONITOR_OP_GET_PROCESS_STATS 4U

#define INFINOS_MONITOR_PROCESS_COUNT 6U
#define INFINOS_MONITOR_PROCESS_RECORD_WORDS 5U
#define INFINOS_MONITOR_PROCESS_TOTAL_INDEX (1U + INFINOS_MONITOR_PROCESS_COUNT * INFINOS_MONITOR_PROCESS_RECORD_WORDS)
#define INFINOS_MONITOR_PROCESS_STATS_WORDS (INFINOS_MONITOR_PROCESS_TOTAL_INDEX + 1U)

#define INFINOS_MONITOR_PERMISSION_READ 1U

#define INFINOS_MONITOR_ID_WORDS 4U
#define INFINOS_MONITOR_AUTHORIZE_REQUEST_WORDS 8U
#define INFINOS_MONITOR_VALIDATE_REQUEST_WORDS 7U
#define INFINOS_MONITOR_REVOKE_REQUEST_WORDS 7U
#define INFINOS_MONITOR_AUTHORIZE_RESPONSE_WORDS 3U
#define INFINOS_MONITOR_RESPONSE_WORDS 1U

#define INFINOS_MONITOR_MAX_LEASES 32U
#define INFINOS_MONITOR_MAX_LEASE_SECONDS 60U
#define INFINOS_MONITOR_COUNTER_HZ 62500000ULL
#define INFINOS_MONITOR_MAX_LEASE_TICKS \
    (INFINOS_MONITOR_COUNTER_HZ * INFINOS_MONITOR_MAX_LEASE_SECONDS)

#define INFINOS_MONITOR_STATUS_OK 0U
#define INFINOS_MONITOR_STATUS_DENIED 1U
#define INFINOS_MONITOR_STATUS_INVALID 2U
#define INFINOS_MONITOR_STATUS_EXPIRED 3U
#define INFINOS_MONITOR_STATUS_NOT_FOUND 4U

typedef uint32_t infinos_monitor_status_t;
typedef uint32_t infinos_monitor_operation_t;
typedef uint64_t infinos_monitor_lease_id_t;

typedef struct {
    uint32_t version;
    uint32_t operation;
    uint64_t object_id[INFINOS_MONITOR_ID_WORDS];
    uint32_t permissions;
    uint64_t duration_ticks;
} infinos_monitor_authorize_request_t;

typedef struct {
    infinos_monitor_status_t status;
    infinos_monitor_lease_id_t lease_id;
    uint64_t expiry_ticks;
} infinos_monitor_authorize_response_t;

_Static_assert(sizeof(infinos_monitor_authorize_request_t) == 56,
               "Unexpected Monitor authorize request size");
_Static_assert(sizeof(infinos_monitor_authorize_response_t) == 24,
               "Unexpected Monitor authorize response size");

#endif
