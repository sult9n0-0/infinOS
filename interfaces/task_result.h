#ifndef INFINOS_TASK_RESULT_H
#define INFINOS_TASK_RESULT_H

#include <stdint.h>
#include "object_store.h"

#define INFINOS_TASK_RESULT_CAPACITY 16U

typedef enum {
    INFINOS_TASK_RESULT_QUEUE = 1U,
    INFINOS_TASK_RESULT_DAG = 2U
} infinos_task_result_source_t;

typedef enum {
    INFINOS_TASK_RESULT_OK = 0U,
    INFINOS_TASK_RESULT_NOT_FOUND = 1U,
    INFINOS_TASK_RESULT_INVALID = 2U,
    INFINOS_TASK_RESULT_DUPLICATE = 3U
} infinos_task_result_status_t;

typedef struct {
    uint32_t source;
    uint32_t request_id;
    infinos_object_id_t object_id;
    uint32_t valid;
} infinos_task_result_entry_t;

typedef struct {
    infinos_task_result_entry_t entries[INFINOS_TASK_RESULT_CAPACITY];
    uint32_t next_slot;
} infinos_task_result_table_t;

void infinos_task_result_init(infinos_task_result_table_t *table);

infinos_task_result_status_t infinos_task_result_commit(
    infinos_task_result_table_t *table,
    infinos_task_result_source_t source,
    uint32_t request_id,
    const infinos_object_id_t object_id
);

infinos_task_result_status_t infinos_task_result_get(
    const infinos_task_result_table_t *table,
    infinos_task_result_source_t source,
    uint32_t request_id,
    infinos_object_id_t object_id
);

#endif
