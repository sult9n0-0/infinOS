#ifndef INFINOS_TASK_QUEUE_H
#define INFINOS_TASK_QUEUE_H

#include <stdint.h>

#define INFINOS_TASK_QUEUE_CAPACITY 8U

typedef enum {
    INFINOS_TASK_QUEUED = 0U,
    INFINOS_TASK_RUNNING = 1U,
    INFINOS_TASK_COMPLETED = 2U,
    INFINOS_TASK_FAILED = 3U,
    INFINOS_TASK_BLOCKED = 4U
} infinos_task_state_t;

typedef struct {
    uint32_t request_id;
    uint32_t task_type;
    uint32_t payload;
    infinos_task_state_t state;
} infinos_task_entry_t;

typedef struct {
    infinos_task_entry_t entries[INFINOS_TASK_QUEUE_CAPACITY];
    uint32_t fifo[INFINOS_TASK_QUEUE_CAPACITY];
    uint32_t fifo_head;
    uint32_t fifo_tail;
    uint32_t fifo_count;
    uint32_t next_request_id;
} infinos_task_queue_t;

void infinos_task_queue_init(infinos_task_queue_t *queue);

int infinos_task_queue_submit(
    infinos_task_queue_t *queue,
    uint32_t task_type,
    uint32_t payload,
    uint32_t *request_id
);

int infinos_task_queue_start_next(
    infinos_task_queue_t *queue,
    infinos_task_entry_t *task
);

int infinos_task_queue_finish(
    infinos_task_queue_t *queue,
    uint32_t request_id,
    int success
);

int infinos_task_queue_get(
    const infinos_task_queue_t *queue,
    uint32_t request_id,
    infinos_task_entry_t *task
);

#endif
