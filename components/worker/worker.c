#include <microkit.h>
#include "task_protocol.h"
#include "task_validation.h"
#include "task_queue.h"
#include "task_dag.h"

static infinos_task_queue_t task_queue;
static infinos_task_dag_t task_dag;

static microkit_msginfo queue_response(
    infinos_status_t status,
    uint32_t request_id,
    uint32_t value,
    uint32_t extra)
{
    microkit_mr_set(0, status);
    microkit_mr_set(1, request_id);
    microkit_mr_set(2, value);
    microkit_mr_set(3, extra);

    return microkit_msginfo_new(
        0, INFINOS_TASK_QUEUE_RESPONSE_WORDS);
}

static microkit_msginfo handle_queue_request(
    seL4_Word count)
{
    if (count != INFINOS_TASK_QUEUE_REQUEST_WORDS ||
        count > INFINOS_IPC_MAX_WORDS) {
        return queue_response(INFINOS_STATUS_INVALID, 0U, 0U, 0U);
    }

    uint32_t version = (uint32_t)microkit_mr_get(0);
    uint32_t operation = (uint32_t)microkit_mr_get(1);
    uint32_t arg1 = (uint32_t)microkit_mr_get(2);
    uint32_t arg2 = (uint32_t)microkit_mr_get(3);

    if (version != INFINOS_PROTOCOL_VERSION) {
        return queue_response(
            INFINOS_STATUS_UNSUPPORTED_VERSION, 0U, 0U, 0U);
    }

    if (operation == INFINOS_TASK_OP_SUBMIT) {
        infinos_status_t validation = infinos_validate_task(
            version,
            INFINOS_MSG_TASK,
            INFINOS_MSG_WORDS,
            arg1,
            arg2);

        if (validation != INFINOS_STATUS_OK) {
            return queue_response(validation, 0U, 0U, 0U);
        }

        uint32_t request_id = 0U;

        if (!infinos_task_queue_submit(
                &task_queue, arg1, arg2, &request_id)) {
            return queue_response(
                INFINOS_STATUS_FULL, 0U, 0U, 0U);
        }

        return queue_response(
            INFINOS_STATUS_OK,
            request_id,
            INFINOS_TASK_QUEUED,
            0U);
    }

    if (operation == INFINOS_TASK_OP_DEQUEUE) {
        if (arg1 != 0U || arg2 != 0U) {
            return queue_response(
                INFINOS_STATUS_INVALID, 0U, 0U, 0U);
        }

        infinos_task_entry_t task;

        if (!infinos_task_queue_start_next(&task_queue, &task)) {
            return queue_response(
                INFINOS_STATUS_NOT_FOUND, 0U, 0U, 0U);
        }

        return queue_response(
            INFINOS_STATUS_OK,
            task.request_id,
            task.task_type,
            task.payload);
    }

    if (operation == INFINOS_TASK_OP_COMPLETE) {
        if (arg1 == 0U || arg2 > 1U) {
            return queue_response(
                INFINOS_STATUS_INVALID, 0U, 0U, 0U);
        }

        infinos_task_entry_t task;

        if (!infinos_task_queue_get(&task_queue, arg1, &task)) {
            return queue_response(
                INFINOS_STATUS_NOT_FOUND, arg1, 0U, 0U);
        }

        if (task.state != INFINOS_TASK_RUNNING) {
            return queue_response(
                INFINOS_STATUS_BAD_STATE, arg1, task.state, 0U);
        }

        if (!infinos_task_queue_finish(
                &task_queue, arg1, (int)arg2)) {
            return queue_response(
                INFINOS_STATUS_BAD_STATE, arg1, 0U, 0U);
        }

        if (!infinos_task_queue_get(&task_queue, arg1, &task)) {
            return queue_response(
                INFINOS_STATUS_NOT_FOUND, arg1, 0U, 0U);
        }

        return queue_response(
            INFINOS_STATUS_OK, arg1, task.state, 0U);
    }

    if (operation == INFINOS_TASK_OP_STATUS) {
        if (arg1 == 0U || arg2 != 0U) {
            return queue_response(
                INFINOS_STATUS_INVALID, 0U, 0U, 0U);
        }

        infinos_task_entry_t task;

        if (!infinos_task_queue_get(&task_queue, arg1, &task)) {
            return queue_response(
                INFINOS_STATUS_NOT_FOUND, arg1, 0U, 0U);
        }

        return queue_response(
            INFINOS_STATUS_OK,
            task.request_id,
            task.state,
            0U);
    }

    return queue_response(INFINOS_STATUS_INVALID, 0U, 0U, 0U);
}


static microkit_msginfo dag_response(
    infinos_status_t status,
    uint32_t request_id,
    uint32_t value,
    uint32_t extra)
{
    microkit_mr_set(0, status);
    microkit_mr_set(1, request_id);
    microkit_mr_set(2, value);
    microkit_mr_set(3, extra);

    return microkit_msginfo_new(
        0, INFINOS_TASK_DAG_RESPONSE_WORDS);
}

static microkit_msginfo handle_dag_request(seL4_Word count)
{
    if (count != INFINOS_TASK_DAG_REQUEST_WORDS ||
        count > INFINOS_IPC_MAX_WORDS) {
        return dag_response(INFINOS_STATUS_INVALID, 0U, 0U, 0U);
    }

    uint32_t version = (uint32_t)microkit_mr_get(0);
    uint32_t operation = (uint32_t)microkit_mr_get(1);
    uint32_t arg1 = (uint32_t)microkit_mr_get(2);
    uint32_t arg2 = (uint32_t)microkit_mr_get(3);
    uint32_t arg3 = (uint32_t)microkit_mr_get(4);
    uint32_t arg4 = (uint32_t)microkit_mr_get(5);

    if (version != INFINOS_PROTOCOL_VERSION) {
        return dag_response(
            INFINOS_STATUS_UNSUPPORTED_VERSION, 0U, 0U, 0U);
    }

    if (operation == INFINOS_DAG_OP_SUBMIT) {
        infinos_status_t validation = infinos_validate_task(
            version, INFINOS_MSG_TASK, INFINOS_MSG_WORDS,
            arg1, arg2);

        if (validation != INFINOS_STATUS_OK) {
            return dag_response(validation, 0U, 0U, 0U);
        }

        validation = infinos_validate_task(
            version, INFINOS_MSG_TASK, INFINOS_MSG_WORDS,
            arg3, arg4);

        if (validation != INFINOS_STATUS_OK) {
            return dag_response(validation, 0U, 0U, 0U);
        }

        uint32_t request_ids[INFINOS_TASK_DAG_STAGES];

        if (!infinos_task_dag_submit(
                &task_dag, arg1, arg2, arg3, arg4, request_ids)) {
            return dag_response(
                INFINOS_STATUS_BAD_STATE, 0U, 0U, 0U);
        }

        return dag_response(
            INFINOS_STATUS_OK,
            request_ids[0],
            request_ids[1],
            task_dag.state);
    }

    if (operation == INFINOS_DAG_OP_DEQUEUE) {
        if (arg1 != 0U || arg2 != 0U ||
            arg3 != 0U || arg4 != 0U) {
            return dag_response(
                INFINOS_STATUS_INVALID, 0U, 0U, 0U);
        }

        infinos_task_dag_entry_t task;

        if (!infinos_task_dag_start_next(&task_dag, &task)) {
            infinos_status_t status =
                task_dag.state == INFINOS_DAG_ACTIVE
                    ? INFINOS_STATUS_BAD_STATE
                    : INFINOS_STATUS_NOT_FOUND;

            return dag_response(status, 0U, 0U, task_dag.state);
        }

        return dag_response(
            INFINOS_STATUS_OK,
            task.request_id,
            task.task_type,
            task.payload);
    }

    if (operation == INFINOS_DAG_OP_COMPLETE) {
        if (arg1 == 0U || arg2 > 1U ||
            arg3 != 0U || arg4 != 0U) {
            return dag_response(
                INFINOS_STATUS_INVALID, 0U, 0U, 0U);
        }

        infinos_task_dag_entry_t task;

        if (!infinos_task_dag_get(&task_dag, arg1, &task)) {
            return dag_response(
                INFINOS_STATUS_NOT_FOUND, arg1, 0U, task_dag.state);
        }

        if (task.state != INFINOS_TASK_RUNNING) {
            return dag_response(
                INFINOS_STATUS_BAD_STATE,
                arg1, task.state, task_dag.state);
        }

        if (!infinos_task_dag_complete(
                &task_dag, arg1, (int)arg2)) {
            return dag_response(
                INFINOS_STATUS_BAD_STATE,
                arg1, task.state, task_dag.state);
        }

        if (!infinos_task_dag_get(&task_dag, arg1, &task)) {
            return dag_response(
                INFINOS_STATUS_NOT_FOUND, arg1, 0U, task_dag.state);
        }

        return dag_response(
            INFINOS_STATUS_OK,
            arg1,
            task.state,
            task_dag.state);
    }

    if (operation == INFINOS_DAG_OP_STATUS) {
        if (arg1 == 0U || arg2 != 0U ||
            arg3 != 0U || arg4 != 0U) {
            return dag_response(
                INFINOS_STATUS_INVALID, 0U, 0U, 0U);
        }

        infinos_task_dag_entry_t task;

        if (!infinos_task_dag_get(&task_dag, arg1, &task)) {
            return dag_response(
                INFINOS_STATUS_NOT_FOUND, arg1, 0U, task_dag.state);
        }

        return dag_response(
            INFINOS_STATUS_OK,
            task.request_id,
            task.state,
            task_dag.state);
    }

    return dag_response(INFINOS_STATUS_INVALID, 0U, 0U, 0U);
}

microkit_msginfo protected(
    microkit_channel ch __attribute__((unused)),
    microkit_msginfo msginfo)
{
    seL4_Word label = microkit_msginfo_get_label(msginfo);
    seL4_Word count = microkit_msginfo_get_count(msginfo);

    if (label == INFINOS_MSG_TASK_QUEUE) {
        return handle_queue_request(count);
    }

    if (label == INFINOS_MSG_TASK_DAG) {
        return handle_dag_request(count);
    }

    if (label != INFINOS_MSG_TASK ||
        count != INFINOS_MSG_WORDS ||
        count > INFINOS_IPC_MAX_WORDS) {
        microkit_mr_set(0, INFINOS_STATUS_INVALID);
        return microkit_msginfo_new(0, 1);
    }

    const infinos_task_request_t task = {
        .version = (uint32_t)microkit_mr_get(0),
        .task_id = (uint32_t)microkit_mr_get(1),
        .payload = (uint32_t)microkit_mr_get(2)
    };

    infinos_status_t status = infinos_validate_task(
        task.version,
        (uint32_t)label,
        (uint32_t)count,
        task.task_id,
        task.payload);

    if (status == INFINOS_STATUS_OK) {
        microkit_dbg_puts(
            "INFINOS|WORKER: authorized task received\n");
    }

    microkit_mr_set(0, status);
    return microkit_msginfo_new(0, 1);
}

void init(void)
{
    infinos_task_queue_init(&task_queue);
    infinos_task_dag_init(&task_dag);
    microkit_dbg_puts("INFINOS|WORKER: passive server ready\n");
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts(
        "INFINOS|WORKER: unexpected notification\n");
}
