#include <microkit.h>
#include <stdint.h>
#include "task_protocol.h"
#include "task_validation.h"
#include "task_queue.h"
#include "task_dag.h"
#include "task_result.h"

static infinos_task_queue_t task_queue;
static infinos_task_dag_t task_dag;
static infinos_task_result_table_t task_results;

static microkit_msginfo handle_task_stats(void)
{
    uint32_t queue_counts[5] = {0U};
    uint32_t dag_counts[4] = {0U};

    for (uint32_t i = 0U; i < INFINOS_TASK_QUEUE_CAPACITY; i++) {
        const infinos_task_entry_t *entry = &task_queue.entries[i];

        if (entry->request_id == 0U) {
            continue;
        }

        if (entry->state <= INFINOS_TASK_BLOCKED) {
            queue_counts[entry->state]++;
        }
    }

    for (uint32_t i = 0U; i < INFINOS_TASK_DAG_STAGES; i++) {
        const infinos_task_dag_entry_t *entry = &task_dag.entries[i];

        if (entry->request_id == 0U) {
            continue;
        }

        if (entry->state == INFINOS_TASK_QUEUED) {
            dag_counts[0]++;
        } else if (entry->state == INFINOS_TASK_RUNNING) {
            dag_counts[1]++;
        } else if (entry->state == INFINOS_TASK_COMPLETED) {
            dag_counts[2]++;
        } else if (entry->state == INFINOS_TASK_FAILED) {
            dag_counts[3]++;
        }
    }

    microkit_mr_set(0, INFINOS_STATUS_OK);
    microkit_mr_set(1, INFINOS_TASK_QUEUE_CAPACITY);
    microkit_mr_set(2, task_queue.fifo_count);

    for (uint32_t i = 0U; i < 5U; i++) {
        microkit_mr_set((seL4_Uint8)(i + 3U), queue_counts[i]);
    }

    microkit_mr_set(8, task_dag.state);

    for (uint32_t i = 0U; i < 4U; i++) {
        microkit_mr_set((seL4_Uint8)(i + 9U), dag_counts[i]);
    }

    return microkit_msginfo_new(
        0, INFINOS_TASK_STATS_RESPONSE_WORDS);
}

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

static microkit_msginfo result_response(
    infinos_status_t status,
    uint32_t request_id,
    const infinos_object_id_t object_id)
{
    microkit_mr_set(0, status);
    microkit_mr_set(1, request_id);

    for (uint32_t word = 0U; word < 4U; ++word) {
        uint64_t value = 0U;

        for (uint32_t byte = 0U; byte < 8U; ++byte) {
            value |= (uint64_t)object_id[word * 8U + byte]
                     << (byte * 8U);
        }

        microkit_mr_set((seL4_Uint8)(word + 2U), value);
    }

    return microkit_msginfo_new(
        0, INFINOS_TASK_RESULT_RESPONSE_WORDS);
}

static int decode_result_digest(infinos_object_id_t object_id)
{
    for (uint32_t word = 0U; word < 4U; ++word) {
        uint64_t value = microkit_mr_get((seL4_Uint8)(word + 3U));

        for (uint32_t byte = 0U; byte < 8U; ++byte) {
            object_id[word * 8U + byte] =
                (uint8_t)(value >> (byte * 8U));
        }
    }

    return 1;
}

static microkit_msginfo handle_queue_get_result(uint32_t request_id)
{
    infinos_object_id_t object_id = {0};
    infinos_task_entry_t task;

    if (request_id == 0U) {
        return result_response(INFINOS_STATUS_INVALID, request_id, object_id);
    }

    if (!infinos_task_queue_get(&task_queue, request_id, &task)) {
        return result_response(INFINOS_STATUS_NOT_FOUND, request_id, object_id);
    }

    if (task.state != INFINOS_TASK_COMPLETED) {
        return result_response(INFINOS_STATUS_BAD_STATE, request_id, object_id);
    }

    if (infinos_task_result_get(
            &task_results, INFINOS_TASK_RESULT_QUEUE,
            request_id, object_id) != INFINOS_TASK_RESULT_OK) {
        return result_response(INFINOS_STATUS_NOT_FOUND, request_id, object_id);
    }

    return result_response(INFINOS_STATUS_OK, request_id, object_id);
}

static microkit_msginfo handle_queue_result_request(seL4_Word count)
{
    if (count != INFINOS_TASK_RESULT_REQUEST_WORDS ||
        count > INFINOS_IPC_MAX_WORDS) {
        return queue_response(INFINOS_STATUS_INVALID, 0U, 0U, 0U);
    }

    uint32_t version = (uint32_t)microkit_mr_get(0);
    uint32_t operation = (uint32_t)microkit_mr_get(1);
    uint32_t request_id = (uint32_t)microkit_mr_get(2);

    if (version != INFINOS_PROTOCOL_VERSION) {
        return queue_response(
            INFINOS_STATUS_UNSUPPORTED_VERSION, 0U, 0U, 0U);
    }

    if (request_id == 0U) {
        return queue_response(INFINOS_STATUS_INVALID, request_id, 0U, 0U);
    }

    if (operation == INFINOS_TASK_OP_GET_RESULT) {
        return handle_queue_get_result(request_id);
    }

    if (operation != INFINOS_TASK_OP_COMMIT_RESULT) {
        return queue_response(INFINOS_STATUS_INVALID, request_id, 0U, 0U);
    }

    infinos_task_entry_t task;

    if (!infinos_task_queue_get(&task_queue, request_id, &task)) {
        return queue_response(
            INFINOS_STATUS_NOT_FOUND, request_id, 0U, 0U);
    }

    if (task.state != INFINOS_TASK_RUNNING) {
        return queue_response(
            INFINOS_STATUS_BAD_STATE, request_id, task.state, 0U);
    }

    infinos_object_id_t object_id;
    decode_result_digest(object_id);

    infinos_task_result_status_t result_status =
        infinos_task_result_commit(
            &task_results,
            INFINOS_TASK_RESULT_QUEUE,
            request_id,
            object_id);

    if (result_status != INFINOS_TASK_RESULT_OK) {
        uint32_t status =
            result_status == INFINOS_TASK_RESULT_DUPLICATE
                ? INFINOS_STATUS_BAD_STATE
                : INFINOS_STATUS_INVALID;

        return queue_response(status, request_id, task.state, 0U);
    }

    if (!infinos_task_queue_finish(&task_queue, request_id, 1)) {
        return queue_response(
            INFINOS_STATUS_BAD_STATE, request_id, task.state, 0U);
    }

    return queue_response(
        INFINOS_STATUS_OK, request_id, INFINOS_TASK_COMPLETED, 0U);
}

static microkit_msginfo handle_queue_request(
    seL4_Word count)
{
    if (count == INFINOS_TASK_RESULT_REQUEST_WORDS) {
        return handle_queue_result_request(count);
    }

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

    if (operation == INFINOS_TASK_OP_STATS) {
        if (arg1 != 0U || arg2 != 0U) {
            return queue_response(
                INFINOS_STATUS_INVALID, 0U, 0U, 0U);
        }
        return handle_task_stats();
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
        if (arg1 == 0U || arg2 != 0U) {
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

static microkit_msginfo handle_dag_get_result(uint32_t request_id)
{
    infinos_object_id_t object_id = {0};
    infinos_task_dag_entry_t task;

    if (request_id == 0U) {
        return result_response(INFINOS_STATUS_INVALID, request_id, object_id);
    }

    if (!infinos_task_dag_get(&task_dag, request_id, &task)) {
        return result_response(INFINOS_STATUS_NOT_FOUND, request_id, object_id);
    }

    if (task.state != INFINOS_TASK_COMPLETED) {
        return result_response(INFINOS_STATUS_BAD_STATE, request_id, object_id);
    }

    if (infinos_task_result_get(
            &task_results, INFINOS_TASK_RESULT_DAG,
            request_id, object_id) != INFINOS_TASK_RESULT_OK) {
        return result_response(INFINOS_STATUS_NOT_FOUND, request_id, object_id);
    }

    return result_response(INFINOS_STATUS_OK, request_id, object_id);
}

static microkit_msginfo handle_dag_result_request(seL4_Word count)
{
    if (count != INFINOS_TASK_RESULT_REQUEST_WORDS ||
        count > INFINOS_IPC_MAX_WORDS) {
        return dag_response(INFINOS_STATUS_INVALID, 0U, 0U, 0U);
    }

    uint32_t version = (uint32_t)microkit_mr_get(0);
    uint32_t operation = (uint32_t)microkit_mr_get(1);
    uint32_t request_id = (uint32_t)microkit_mr_get(2);

    if (version != INFINOS_PROTOCOL_VERSION) {
        return dag_response(
            INFINOS_STATUS_UNSUPPORTED_VERSION, 0U, 0U, 0U);
    }

    if (request_id == 0U) {
        return dag_response(INFINOS_STATUS_INVALID, request_id, 0U, 0U);
    }

    if (operation == INFINOS_DAG_OP_GET_RESULT) {
        return handle_dag_get_result(request_id);
    }

    if (operation != INFINOS_DAG_OP_COMMIT_RESULT) {
        return dag_response(INFINOS_STATUS_INVALID, request_id, 0U, 0U);
    }

    infinos_task_dag_entry_t task;

    if (!infinos_task_dag_get(&task_dag, request_id, &task)) {
        return dag_response(
            INFINOS_STATUS_NOT_FOUND, request_id, 0U, task_dag.state);
    }

    if (task.state != INFINOS_TASK_RUNNING ||
        task_dag.state != INFINOS_DAG_ACTIVE ||
        task_dag.fifo_count != 0U) {
        return dag_response(
            INFINOS_STATUS_BAD_STATE,
            request_id, task.state, task_dag.state);
    }

    if (task_dag.entries[0].request_id == request_id) {
        if (task_dag.entries[1].state != INFINOS_TASK_BLOCKED) {
            return dag_response(
                INFINOS_STATUS_BAD_STATE,
                request_id, task.state, task_dag.state);
        }
    } else if (task_dag.entries[1].request_id == request_id) {
        if (task_dag.entries[0].state != INFINOS_TASK_COMPLETED) {
            return dag_response(
                INFINOS_STATUS_BAD_STATE,
                request_id, task.state, task_dag.state);
        }
    } else {
        return dag_response(
            INFINOS_STATUS_NOT_FOUND,
            request_id, task.state, task_dag.state);
    }

    infinos_object_id_t object_id;
    decode_result_digest(object_id);

    infinos_task_result_status_t result_status =
        infinos_task_result_commit(
            &task_results,
            INFINOS_TASK_RESULT_DAG,
            request_id,
            object_id);

    if (result_status != INFINOS_TASK_RESULT_OK) {
        uint32_t status =
            result_status == INFINOS_TASK_RESULT_DUPLICATE
                ? INFINOS_STATUS_BAD_STATE
                : INFINOS_STATUS_INVALID;

        return dag_response(
            status, request_id, task.state, task_dag.state);
    }

    if (!infinos_task_dag_complete(&task_dag, request_id, 1)) {
        return dag_response(
            INFINOS_STATUS_BAD_STATE,
            request_id, task.state, task_dag.state);
    }

    if (!infinos_task_dag_get(&task_dag, request_id, &task)) {
        return dag_response(
            INFINOS_STATUS_NOT_FOUND, request_id, 0U, task_dag.state);
    }

    return dag_response(
        INFINOS_STATUS_OK,
        request_id,
        task.state,
        task_dag.state);
}

static microkit_msginfo handle_dag_request(seL4_Word count)
{
    if (count == INFINOS_TASK_RESULT_REQUEST_WORDS) {
        return handle_dag_result_request(count);
    }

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
    infinos_task_result_init(&task_results);
    microkit_dbg_puts("INFINOS|WORKER: passive server ready\n");
}

void notified(microkit_channel ch __attribute__((unused)))
{
    microkit_dbg_puts(
        "INFINOS|WORKER: unexpected notification\n");
}
