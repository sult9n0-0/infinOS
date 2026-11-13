#ifndef INFINOS_TASK_DAG_H
#define INFINOS_TASK_DAG_H

#include <stdint.h>
#include "task_queue.h"

#define INFINOS_TASK_DAG_STAGES 2U

typedef enum {
    INFINOS_DAG_EMPTY = 0U,
    INFINOS_DAG_ACTIVE = 1U,
    INFINOS_DAG_COMPLETED = 2U,
    INFINOS_DAG_FAILED = 3U
} infinos_task_dag_state_t;

typedef struct {
    uint32_t request_id;
    uint32_t task_type;
    uint32_t payload;
    infinos_task_state_t state;
} infinos_task_dag_entry_t;

typedef struct {
    infinos_task_dag_entry_t entries[INFINOS_TASK_DAG_STAGES];
    uint32_t fifo[INFINOS_TASK_DAG_STAGES];
    uint32_t fifo_head;
    uint32_t fifo_tail;
    uint32_t fifo_count;
    uint32_t next_request_id;
    infinos_task_dag_state_t state;
} infinos_task_dag_t;

void infinos_task_dag_init(infinos_task_dag_t *dag);

int infinos_task_dag_submit(
    infinos_task_dag_t *dag,
    uint32_t first_task_type,
    uint32_t first_payload,
    uint32_t second_task_type,
    uint32_t second_payload,
    uint32_t request_ids[INFINOS_TASK_DAG_STAGES]
);

int infinos_task_dag_start_next(
    infinos_task_dag_t *dag,
    infinos_task_dag_entry_t *task
);

int infinos_task_dag_complete(
    infinos_task_dag_t *dag,
    uint32_t request_id,
    int success
);

int infinos_task_dag_get(
    const infinos_task_dag_t *dag,
    uint32_t request_id,
    infinos_task_dag_entry_t *task
);

#endif
