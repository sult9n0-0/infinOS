#include <stdio.h>
#include "task_queue.h"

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
    infinos_task_queue_t queue;
    infinos_task_entry_t task;
    uint32_t ids[INFINOS_TASK_QUEUE_CAPACITY];

    infinos_task_queue_init(&queue);

    CHECK(
        infinos_task_queue_submit(&queue, 1U, 42U, &ids[0]),
        "first task accepted"
    );

    CHECK(
        infinos_task_queue_submit(&queue, 1U, 43U, &ids[1]),
        "second task accepted"
    );

    CHECK(
        ids[0] != ids[1],
        "request IDs are unique"
    );

    CHECK(
        infinos_task_queue_start_next(&queue, &task) &&
        task.request_id == ids[0] &&
        task.state == INFINOS_TASK_RUNNING,
        "FIFO starts first submitted task"
    );

    CHECK(
        infinos_task_queue_finish(&queue, ids[0], 1),
        "running task completes"
    );

    CHECK(
        infinos_task_queue_get(&queue, ids[0], &task) &&
        task.state == INFINOS_TASK_COMPLETED,
        "completed status retained"
    );

    CHECK(
        infinos_task_queue_start_next(&queue, &task) &&
        task.request_id == ids[1],
        "FIFO starts second submitted task"
    );

    CHECK(
        infinos_task_queue_finish(&queue, ids[1], 0),
        "failed task recorded"
    );

    CHECK(
        infinos_task_queue_get(&queue, ids[1], &task) &&
        task.state == INFINOS_TASK_FAILED,
        "failed status retained"
    );

    for (uint32_t i = 0U; i < INFINOS_TASK_QUEUE_CAPACITY; i++) {
        CHECK(
            infinos_task_queue_submit(&queue, 1U, i, &ids[i]),
            "queue accepts task within capacity"
        );
    }

    uint32_t extra_id = 0U;
    CHECK(
        !infinos_task_queue_submit(&queue, 1U, 99U, &extra_id),
        "queue rejects task beyond capacity"
    );


    /* Circular FIFO wraparound */
    infinos_task_queue_init(&queue);

    for (uint32_t i = 0U; i < 6U; i++) {
        CHECK(
            infinos_task_queue_submit(&queue, 1U, i, &ids[i]),
            "wraparound setup accepts task"
        );
    }

    for (uint32_t i = 0U; i < 5U; i++) {
        CHECK(
            infinos_task_queue_start_next(&queue, &task) &&
            task.request_id == ids[i],
            "wraparound setup dequeues in FIFO order"
        );
    }

    CHECK(
        infinos_task_queue_submit(&queue, 1U, 6U, &ids[6]) &&
        infinos_task_queue_submit(&queue, 1U, 7U, &ids[7]),
        "FIFO accepts tasks before tail wraps"
    );

    CHECK(
        infinos_task_queue_finish(&queue, ids[0], 1),
        "complete task to free an entry slot"
    );

    uint32_t wrapped_id = 0U;
    CHECK(
        infinos_task_queue_submit(&queue, 1U, 8U, &wrapped_id) &&
        queue.fifo[0] == wrapped_id &&
        queue.fifo_tail == 1U,
        "FIFO inserts task at wrapped tail index zero"
    );

    CHECK(
        infinos_task_queue_start_next(&queue, &task) &&
        task.request_id == ids[5],
        "FIFO preserves task before wrapped entries"
    );

    CHECK(
        infinos_task_queue_start_next(&queue, &task) &&
        task.request_id == ids[6],
        "FIFO dequeues first wrapped entry"
    );

    CHECK(
        infinos_task_queue_start_next(&queue, &task) &&
        task.request_id == ids[7],
        "FIFO dequeues second wrapped entry"
    );

    CHECK(
        infinos_task_queue_start_next(&queue, &task) &&
        task.request_id == wrapped_id,
        "FIFO dequeues task inserted at index zero"
    );

    CHECK(
        !infinos_task_queue_start_next(&queue, &task),
        "wrapped FIFO becomes empty"
    );

    /* Terminal slot reuse */
    infinos_task_queue_init(&queue);

    uint32_t old_id = 0U;
    uint32_t new_id = 0U;
    uint32_t pending_id = 0U;

    CHECK(
        infinos_task_queue_submit(&queue, 1U, 10U, &old_id) &&
        infinos_task_queue_start_next(&queue, &task) &&
        infinos_task_queue_finish(&queue, old_id, 1),
        "slot reuse setup completes first task"
    );

    CHECK(
        infinos_task_queue_submit(&queue, 1U, 20U, &new_id) &&
        new_id != old_id,
        "completed slot accepts a new task"
    );

    CHECK(
        infinos_task_queue_submit(&queue, 1U, 30U, &pending_id),
        "another queued task is accepted"
    );

    CHECK(
        !infinos_task_queue_get(&queue, old_id, &task),
        "reused slot no longer exposes old request"
    );

    CHECK(
        infinos_task_queue_get(&queue, new_id, &task) &&
        task.payload == 20U &&
        task.state == INFINOS_TASK_QUEUED,
        "reused slot contains new task"
    );

    CHECK(
        infinos_task_queue_get(&queue, pending_id, &task) &&
        task.payload == 30U &&
        task.state == INFINOS_TASK_QUEUED,
        "slot reuse preserves other queued task"
    );

    /* Invalid state transitions */
    infinos_task_queue_init(&queue);

    uint32_t invalid_id = 0U;

    CHECK(
        infinos_task_queue_submit(&queue, 1U, 42U, &invalid_id),
        "invalid transition setup submits task"
    );

    CHECK(
        !infinos_task_queue_finish(&queue, invalid_id, 1),
        "queued task cannot be completed"
    );

    CHECK(
        !infinos_task_queue_finish(&queue, 0xFFFFFFFFU, 1),
        "unknown request cannot be completed"
    );

    CHECK(
        infinos_task_queue_start_next(&queue, &task),
        "invalid transition task enters running state"
    );

    CHECK(
        infinos_task_queue_finish(&queue, invalid_id, 1),
        "running task can be completed"
    );

    CHECK(
        !infinos_task_queue_finish(&queue, invalid_id, 1),
        "completed task cannot be completed twice"
    );

    CHECK(
        !infinos_task_queue_finish(&queue, 0U, 1),
        "zero request ID cannot be completed"
    );

    return 0;
}
