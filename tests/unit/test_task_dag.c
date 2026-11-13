#include <stdio.h>
#include "task_dag.h"

#define CHECK(condition, message) \
    do { \
        if (!(condition)) { \
            printf("FAIL: %s\n", message); \
            return 1; \
        } \
        printf("PASS: %s\n", message); \
    } while (0)

int main(void)
{
    infinos_task_dag_t dag;
    infinos_task_dag_entry_t task;
    infinos_task_dag_entry_t status;
    uint32_t ids[INFINOS_TASK_DAG_STAGES];

    infinos_task_dag_init(&dag);

    /* Successful dependency execution. */
    CHECK(
        infinos_task_dag_submit(
            &dag, 1U, 100U, 2U, 200U, ids),
        "two-stage workflow accepted"
    );

    CHECK(
        ids[0] != ids[1],
        "stage request IDs are unique"
    );

    CHECK(
        infinos_task_dag_get(&dag, ids[1], &status) &&
        status.state == INFINOS_TASK_BLOCKED,
        "Stage B initially blocked"
    );

    CHECK(
        infinos_task_dag_start_next(&dag, &task) &&
        task.request_id == ids[0] &&
        task.state == INFINOS_TASK_RUNNING,
        "Stage A starts first"
    );

    CHECK(
        !infinos_task_dag_start_next(&dag, &task),
        "Stage B cannot start before Stage A succeeds"
    );

    CHECK(
        !infinos_task_dag_complete(&dag, ids[1], 1),
        "blocked Stage B cannot complete"
    );

    CHECK(
        infinos_task_dag_complete(&dag, ids[0], 1),
        "Stage A completes successfully"
    );

    CHECK(
        infinos_task_dag_get(&dag, ids[0], &status) &&
        status.state == INFINOS_TASK_COMPLETED,
        "Stage A completed status retained"
    );

    CHECK(
        infinos_task_dag_get(&dag, ids[1], &status) &&
        status.state == INFINOS_TASK_QUEUED,
        "Stage B released after Stage A succeeds"
    );

    CHECK(
        infinos_task_dag_start_next(&dag, &task) &&
        task.request_id == ids[1] &&
        task.state == INFINOS_TASK_RUNNING,
        "Stage B starts after dependency release"
    );

    CHECK(
        infinos_task_dag_complete(&dag, ids[1], 1),
        "Stage B completes successfully"
    );

    CHECK(
        dag.state == INFINOS_DAG_COMPLETED,
        "workflow reaches completed state"
    );

    CHECK(
        infinos_task_dag_get(&dag, ids[0], &status) &&
        status.state == INFINOS_TASK_COMPLETED,
        "Stage A status survives Stage B completion"
    );

    /* Failed prerequisite propagation. */
    CHECK(
        infinos_task_dag_submit(
            &dag, 3U, 300U, 4U, 400U, ids),
        "second workflow accepted"
    );

    CHECK(
        ids[0] > task.request_id,
        "request IDs remain monotonic across workflows"
    );

    CHECK(
        infinos_task_dag_start_next(&dag, &task) &&
        task.request_id == ids[0],
        "failure workflow starts Stage A"
    );

    CHECK(
        infinos_task_dag_complete(&dag, ids[0], 0),
        "Stage A failure recorded"
    );

    CHECK(
        dag.state == INFINOS_DAG_FAILED,
        "workflow enters failed state"
    );

    CHECK(
        infinos_task_dag_get(&dag, ids[1], &status) &&
        status.state == INFINOS_TASK_FAILED,
        "Stage B fails when prerequisite fails"
    );

    CHECK(
        !infinos_task_dag_start_next(&dag, &task),
        "failed workflow cannot execute Stage B"
    );

    /* Invalid transitions and arguments. */
    CHECK(
        !infinos_task_dag_complete(&dag, ids[0], 1),
        "failed task cannot complete twice"
    );

    CHECK(
        !infinos_task_dag_complete(&dag, ids[1], 2),
        "invalid completion result rejected"
    );

    CHECK(
        !infinos_task_dag_complete(&dag, 0U, 1),
        "zero request ID rejected"
    );

    CHECK(
        !infinos_task_dag_start_next(&dag, NULL),
        "null task output rejected"
    );

    CHECK(
        !infinos_task_dag_get(&dag, 0U, &status),
        "zero status request ID rejected"
    );

    CHECK(
        !infinos_task_dag_submit(
            &dag, 1U, 1U, 2U, 2U, NULL),
        "null request ID output rejected"
    );

    CHECK(
        !infinos_task_dag_submit(
            NULL, 1U, 1U, 2U, 2U, ids),
        "null DAG rejected"
    );

    /* Rejected completion must not partially mutate the DAG. */
    CHECK(
        infinos_task_dag_submit(
            &dag, 5U, 500U, 6U, 600U, ids),
        "invariant test workflow accepted"
    );

    CHECK(
        infinos_task_dag_start_next(&dag, &task) &&
        task.request_id == ids[0],
        "invariant test starts Stage A"
    );

    /* Simulate corrupted internal state: B is not BLOCKED. */
    dag.entries[1].state = INFINOS_TASK_QUEUED;

    CHECK(
        !infinos_task_dag_complete(&dag, ids[0], 1),
        "completion rejected when Stage B invariant is broken"
    );

    CHECK(
        dag.entries[0].state == INFINOS_TASK_RUNNING,
        "rejected completion preserves Stage A state"
    );

    CHECK(
        dag.entries[1].state == INFINOS_TASK_QUEUED,
        "rejected completion preserves Stage B state"
    );

    CHECK(
        dag.state == INFINOS_DAG_ACTIVE && dag.fifo_count == 0U,
        "rejected completion preserves DAG state and FIFO"
    );

    printf("INFINOS|TASK_DAG_TEST: PASS\n");
    return 0;
}
