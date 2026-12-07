#ifndef INFINOS_TASK_PROTOCOL_H
#define INFINOS_TASK_PROTOCOL_H

#include <stdint.h>

/*
 * InfinOS shared task protocol.
 *
 * Transport: seL4/Microkit IPC message registers.
 * Maximum transport capacity: 120 words on this target.
 * InfinOS application limit: 16 words (128 bytes on AArch64).
 */

#define INFINOS_PROTOCOL_VERSION 1U

#define INFINOS_IPC_MAX_WORDS 16U
#define INFINOS_IPC_WORD_BYTES 8U
#define INFINOS_IPC_MAX_BYTES \
    (INFINOS_IPC_MAX_WORDS * INFINOS_IPC_WORD_BYTES)

#define INFINOS_MSG_TASK 1U
#define INFINOS_MSG_WORDS 3U

#define INFINOS_TASK_ECHO 1U

#define INFINOS_STATUS_OK 0U
#define INFINOS_STATUS_DENIED 1U
#define INFINOS_STATUS_INVALID 2U
#define INFINOS_STATUS_UNSUPPORTED_VERSION 3U

typedef uint32_t infinos_status_t;
typedef uint32_t infinos_message_type_t;
typedef uint32_t infinos_task_id_t;

/*
 * Logical protocol structures.
 *
 * These describe field types and ordering, not a raw seL4 message image.
 * Each field is transmitted in a separate AArch64 message register.
 */
typedef struct {
    uint32_t version;
    uint32_t task_id;
    uint32_t payload;
} infinos_task_request_t;

typedef struct {
    infinos_status_t status;
} infinos_task_response_t;

_Static_assert(sizeof(infinos_task_request_t) == 12,
               "Unexpected task request structure size");
_Static_assert(sizeof(infinos_task_response_t) == 4,
               "Unexpected task response structure size");


/* M09 task queue management protocol */
#define INFINOS_MSG_TASK_QUEUE 2U

#define INFINOS_TASK_OP_SUBMIT   1U
#define INFINOS_TASK_OP_DEQUEUE  2U
#define INFINOS_TASK_OP_COMPLETE 3U
#define INFINOS_TASK_OP_STATUS   4U
#define INFINOS_TASK_OP_COMMIT_RESULT 5U
#define INFINOS_TASK_OP_GET_RESULT    6U
#define INFINOS_TASK_OP_STATS        7U

#define INFINOS_TASK_STATS_RESPONSE_WORDS 13U

#define INFINOS_STATUS_FULL       4U
#define INFINOS_STATUS_NOT_FOUND  5U
#define INFINOS_STATUS_BAD_STATE  6U

#define INFINOS_TASK_QUEUE_REQUEST_WORDS 4U
#define INFINOS_TASK_RESULT_REQUEST_WORDS 7U
#define INFINOS_TASK_QUEUE_RESPONSE_WORDS 4U


/* M10 two-stage task DAG protocol */
#define INFINOS_MSG_TASK_DAG 3U

#define INFINOS_DAG_OP_SUBMIT   1U
#define INFINOS_DAG_OP_DEQUEUE  2U
#define INFINOS_DAG_OP_COMPLETE 3U
#define INFINOS_DAG_OP_STATUS   4U
#define INFINOS_DAG_OP_COMMIT_RESULT 5U
#define INFINOS_DAG_OP_GET_RESULT    6U

#define INFINOS_TASK_DAG_REQUEST_WORDS  6U
#define INFINOS_TASK_DAG_RESPONSE_WORDS 4U
#define INFINOS_TASK_RESULT_RESPONSE_WORDS 6U


#endif /* INFINOS_TASK_PROTOCOL_H */
