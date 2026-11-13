#include <stddef.h>
#include "task_dag.h"

void infinos_task_dag_init(infinos_task_dag_t *dag)
{
    if (dag == NULL) {
        return;
    }

    for (uint32_t i = 0U; i < INFINOS_TASK_DAG_STAGES; i++) {
        dag->entries[i] = (infinos_task_dag_entry_t){
            .request_id = 0U,
            .task_type = 0U,
            .payload = 0U,
            .state = INFINOS_TASK_QUEUED
        };
        dag->fifo[i] = 0U;
    }

    dag->fifo_head = 0U;
    dag->fifo_tail = 0U;
    dag->fifo_count = 0U;
    dag->next_request_id = 1U;
    dag->state = INFINOS_DAG_EMPTY;
}

int infinos_task_dag_submit(
    infinos_task_dag_t *dag,
    uint32_t first_task_type,
    uint32_t first_payload,
    uint32_t second_task_type,
    uint32_t second_payload,
    uint32_t request_ids[INFINOS_TASK_DAG_STAGES])
{
    if (dag == NULL || request_ids == NULL ||
        dag->state == INFINOS_DAG_ACTIVE ||
        dag->fifo_count != 0U ||
        dag->next_request_id == 0U ||
        dag->next_request_id > UINT32_MAX - 1U) {
        return 0;
    }

    uint32_t first_id = dag->next_request_id;
    uint32_t second_id = first_id + 1U;

    dag->entries[0] = (infinos_task_dag_entry_t){
        .request_id = first_id,
        .task_type = first_task_type,
        .payload = first_payload,
        .state = INFINOS_TASK_QUEUED
    };

    dag->entries[1] = (infinos_task_dag_entry_t){
        .request_id = second_id,
        .task_type = second_task_type,
        .payload = second_payload,
        .state = INFINOS_TASK_BLOCKED
    };

    /* Only Stage A is initially runnable. */
    dag->fifo[0] = 0U;
    dag->fifo[1] = 0U;
    dag->fifo_head = 0U;
    dag->fifo_tail = 1U;
    dag->fifo_count = 1U;

    dag->next_request_id = second_id + 1U;
    dag->state = INFINOS_DAG_ACTIVE;

    request_ids[0] = first_id;
    request_ids[1] = second_id;

    return 1;
}

int infinos_task_dag_start_next(
    infinos_task_dag_t *dag,
    infinos_task_dag_entry_t *task)
{
    if (dag == NULL || task == NULL || dag->fifo_count == 0U ||
        dag->state != INFINOS_DAG_ACTIVE) {
        return 0;
    }

    uint32_t stage = dag->fifo[dag->fifo_head];

    if (stage >= INFINOS_TASK_DAG_STAGES ||
        dag->entries[stage].state != INFINOS_TASK_QUEUED) {
        return 0;
    }

    dag->fifo[dag->fifo_head] = 0U;
    dag->fifo_head =
        (dag->fifo_head + 1U) % INFINOS_TASK_DAG_STAGES;
    dag->fifo_count--;

    dag->entries[stage].state = INFINOS_TASK_RUNNING;
    *task = dag->entries[stage];

    return 1;
}

int infinos_task_dag_complete(
    infinos_task_dag_t *dag,
    uint32_t request_id,
    int success)
{
    if (dag == NULL || request_id == 0U ||
        (success != 0 && success != 1) ||
        dag->state != INFINOS_DAG_ACTIVE) {
        return 0;
    }

    uint32_t stage = INFINOS_TASK_DAG_STAGES;

    for (uint32_t i = 0U; i < INFINOS_TASK_DAG_STAGES; i++) {
        if (dag->entries[i].request_id == request_id) {
            stage = i;
            break;
        }
    }

    if (stage >= INFINOS_TASK_DAG_STAGES ||
        dag->entries[stage].state != INFINOS_TASK_RUNNING) {
        return 0;
    }

    /*
     * Validate workflow invariants before changing any task state.
     * A running stage must not coexist with pending FIFO work.
     */
    if (dag->fifo_count != 0U) {
        return 0;
    }

    if (stage == 0U &&
        dag->entries[1].state != INFINOS_TASK_BLOCKED) {
        return 0;
    }

    dag->entries[stage].state = success
        ? INFINOS_TASK_COMPLETED
        : INFINOS_TASK_FAILED;

    if (stage == 0U) {
        if (!success) {
            /* A failed prerequisite makes B permanently unrunnable. */
            dag->entries[1].state = INFINOS_TASK_FAILED;
            dag->state = INFINOS_DAG_FAILED;
            return 1;
        }

        /* A succeeded: release Stage B exactly once. */
        dag->entries[1].state = INFINOS_TASK_QUEUED;
        dag->fifo[dag->fifo_tail] = 1U;
        dag->fifo_tail =
            (dag->fifo_tail + 1U) % INFINOS_TASK_DAG_STAGES;
        dag->fifo_count++;

        return 1;
    }

    dag->state = success
        ? INFINOS_DAG_COMPLETED
        : INFINOS_DAG_FAILED;

    return 1;
}

int infinos_task_dag_get(
    const infinos_task_dag_t *dag,
    uint32_t request_id,
    infinos_task_dag_entry_t *task)
{
    if (dag == NULL || task == NULL || request_id == 0U) {
        return 0;
    }

    for (uint32_t i = 0U; i < INFINOS_TASK_DAG_STAGES; i++) {
        if (dag->entries[i].request_id == request_id) {
            *task = dag->entries[i];
            return 1;
        }
    }

    return 0;
}
