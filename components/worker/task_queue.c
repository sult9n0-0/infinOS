#include <stddef.h>
#include "task_queue.h"

void infinos_task_queue_init(infinos_task_queue_t *queue)
{
    if (queue == NULL) {
        return;
    }

    for (uint32_t i = 0U; i < INFINOS_TASK_QUEUE_CAPACITY; i++) {
        queue->entries[i].request_id = 0U;
        queue->entries[i].task_type = 0U;
        queue->entries[i].payload = 0U;
        queue->entries[i].state = INFINOS_TASK_QUEUED;
        queue->fifo[i] = 0U;
    }

    queue->fifo_head = 0U;
    queue->fifo_tail = 0U;
    queue->fifo_count = 0U;
    queue->next_request_id = 1U;
}

int infinos_task_queue_submit(
    infinos_task_queue_t *queue,
    uint32_t task_type,
    uint32_t payload,
    uint32_t *request_id)
{
    if (queue == NULL || request_id == NULL ||
        queue->fifo_count >= INFINOS_TASK_QUEUE_CAPACITY ||
        queue->next_request_id == 0U) {
        return 0;
    }

    uint32_t slot = INFINOS_TASK_QUEUE_CAPACITY;

    for (uint32_t i = 0U; i < INFINOS_TASK_QUEUE_CAPACITY; i++) {
        if (queue->entries[i].request_id == 0U ||
            queue->entries[i].state == INFINOS_TASK_COMPLETED ||
            queue->entries[i].state == INFINOS_TASK_FAILED) {
            slot = i;
            break;
        }
    }

    if (slot == INFINOS_TASK_QUEUE_CAPACITY) {
        return 0;
    }

    uint32_t id = queue->next_request_id++;

    queue->entries[slot] = (infinos_task_entry_t){
        .request_id = id,
        .task_type = task_type,
        .payload = payload,
        .state = INFINOS_TASK_QUEUED
    };

    queue->fifo[queue->fifo_tail] = id;
    queue->fifo_tail =
        (queue->fifo_tail + 1U) % INFINOS_TASK_QUEUE_CAPACITY;
    queue->fifo_count++;

    *request_id = id;
    return 1;
}

int infinos_task_queue_start_next(
    infinos_task_queue_t *queue,
    infinos_task_entry_t *task)
{
    if (queue == NULL || task == NULL || queue->fifo_count == 0U) {
        return 0;
    }

    uint32_t id = queue->fifo[queue->fifo_head];
    queue->fifo[queue->fifo_head] = 0U;
    queue->fifo_head =
        (queue->fifo_head + 1U) % INFINOS_TASK_QUEUE_CAPACITY;
    queue->fifo_count--;

    for (uint32_t i = 0U; i < INFINOS_TASK_QUEUE_CAPACITY; i++) {
        if (queue->entries[i].request_id == id &&
            queue->entries[i].state == INFINOS_TASK_QUEUED) {
            queue->entries[i].state = INFINOS_TASK_RUNNING;
            *task = queue->entries[i];
            return 1;
        }
    }

    return 0;
}

int infinos_task_queue_finish(
    infinos_task_queue_t *queue,
    uint32_t request_id,
    int success)
{
    if (queue == NULL || request_id == 0U) {
        return 0;
    }

    for (uint32_t i = 0U; i < INFINOS_TASK_QUEUE_CAPACITY; i++) {
        infinos_task_entry_t *entry = &queue->entries[i];

        if (entry->request_id == request_id &&
            entry->state == INFINOS_TASK_RUNNING) {
            entry->state = success
                ? INFINOS_TASK_COMPLETED
                : INFINOS_TASK_FAILED;
            return 1;
        }
    }

    return 0;
}

int infinos_task_queue_get(
    const infinos_task_queue_t *queue,
    uint32_t request_id,
    infinos_task_entry_t *task)
{
    if (queue == NULL || task == NULL || request_id == 0U) {
        return 0;
    }

    for (uint32_t i = 0U; i < INFINOS_TASK_QUEUE_CAPACITY; i++) {
        if (queue->entries[i].request_id == request_id) {
            *task = queue->entries[i];
            return 1;
        }
    }

    return 0;
}
