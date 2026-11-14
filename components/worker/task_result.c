#include <stddef.h>
#include <stdint.h>

#include "task_result.h"

void infinos_task_result_init(infinos_task_result_table_t *table)
{
    if (table == NULL) {
        return;
    }

    table->next_slot = 0U;

    for (size_t i = 0U; i < INFINOS_TASK_RESULT_CAPACITY; ++i) {
        table->entries[i].source = 0U;
        table->entries[i].request_id = 0U;
        table->entries[i].valid = 0U;

        for (size_t j = 0U; j < sizeof(infinos_object_id_t); ++j) {
            table->entries[i].object_id[j] = 0U;
        }
    }
}

infinos_task_result_status_t infinos_task_result_commit(
    infinos_task_result_table_t *table,
    infinos_task_result_source_t source,
    uint32_t request_id,
    const infinos_object_id_t object_id)
{
    if (table == NULL || object_id == NULL || request_id == 0U ||
        (source != INFINOS_TASK_RESULT_QUEUE &&
         source != INFINOS_TASK_RESULT_DAG)) {
        return INFINOS_TASK_RESULT_INVALID;
    }

    for (size_t i = 0U; i < INFINOS_TASK_RESULT_CAPACITY; ++i) {
        const infinos_task_result_entry_t *entry = &table->entries[i];

        if (entry->valid != 0U &&
            entry->source == (uint32_t)source &&
            entry->request_id == request_id) {
            return INFINOS_TASK_RESULT_DUPLICATE;
        }
    }

    if (table->next_slot >= INFINOS_TASK_RESULT_CAPACITY) {
        return INFINOS_TASK_RESULT_INVALID;
    }

    infinos_task_result_entry_t *entry =
        &table->entries[table->next_slot];

    entry->source = (uint32_t)source;
    entry->request_id = request_id;

    for (size_t i = 0U; i < sizeof(infinos_object_id_t); ++i) {
        entry->object_id[i] = object_id[i];
    }

    entry->valid = 1U;
    table->next_slot =
        (table->next_slot + 1U) % INFINOS_TASK_RESULT_CAPACITY;

    return INFINOS_TASK_RESULT_OK;
}

infinos_task_result_status_t infinos_task_result_get(
    const infinos_task_result_table_t *table,
    infinos_task_result_source_t source,
    uint32_t request_id,
    infinos_object_id_t object_id)
{
    if (table == NULL || object_id == NULL || request_id == 0U ||
        (source != INFINOS_TASK_RESULT_QUEUE &&
         source != INFINOS_TASK_RESULT_DAG)) {
        return INFINOS_TASK_RESULT_INVALID;
    }

    for (size_t i = 0U; i < INFINOS_TASK_RESULT_CAPACITY; ++i) {
        const infinos_task_result_entry_t *entry = &table->entries[i];

        if (entry->valid != 0U &&
            entry->source == (uint32_t)source &&
            entry->request_id == request_id) {
            for (size_t j = 0U; j < sizeof(infinos_object_id_t); ++j) {
                object_id[j] = entry->object_id[j];
            }

            return INFINOS_TASK_RESULT_OK;
        }
    }

    return INFINOS_TASK_RESULT_NOT_FOUND;
}
