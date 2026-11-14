#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "task_result.h"

int main(void)
{
    infinos_task_result_table_t table;
    infinos_object_id_t first = {0};
    infinos_object_id_t second = {0};
    infinos_object_id_t output = {0};

    infinos_task_result_init(&table);

    first[0] = 0x11U;
    second[0] = 0x22U;

    assert(infinos_task_result_commit(
        &table, INFINOS_TASK_RESULT_QUEUE, 1U, first)
        == INFINOS_TASK_RESULT_OK);

    assert(infinos_task_result_get(
        &table, INFINOS_TASK_RESULT_QUEUE, 1U, output)
        == INFINOS_TASK_RESULT_OK);

    assert(memcmp(first, output, sizeof(first)) == 0);

    assert(infinos_task_result_commit(
        &table, INFINOS_TASK_RESULT_QUEUE, 1U, second)
        == INFINOS_TASK_RESULT_DUPLICATE);

    assert(infinos_task_result_commit(
        &table, INFINOS_TASK_RESULT_DAG, 1U, second)
        == INFINOS_TASK_RESULT_OK);

    assert(infinos_task_result_get(
        &table, INFINOS_TASK_RESULT_DAG, 1U, output)
        == INFINOS_TASK_RESULT_OK);

    assert(memcmp(second, output, sizeof(second)) == 0);

    assert(infinos_task_result_get(
        &table, INFINOS_TASK_RESULT_QUEUE, 99U, output)
        == INFINOS_TASK_RESULT_NOT_FOUND);

    assert(infinos_task_result_commit(
        &table, INFINOS_TASK_RESULT_QUEUE, 0U, first)
        == INFINOS_TASK_RESULT_INVALID);

    assert(infinos_task_result_commit(
        &table, 99U, 2U, first)
        == INFINOS_TASK_RESULT_INVALID);

    /* Fill the remaining result-history slots. */
    for (uint32_t i = 2U; i <= 15U; ++i) {
        assert(infinos_task_result_commit(
            &table, INFINOS_TASK_RESULT_QUEUE, i, first)
            == INFINOS_TASK_RESULT_OK);
    }

    /* The next commit replaces the oldest association. */
    assert(infinos_task_result_commit(
        &table, INFINOS_TASK_RESULT_QUEUE, 16U, second)
        == INFINOS_TASK_RESULT_OK);

    assert(infinos_task_result_get(
        &table, INFINOS_TASK_RESULT_QUEUE, 1U, output)
        == INFINOS_TASK_RESULT_NOT_FOUND);

    assert(infinos_task_result_get(
        &table, INFINOS_TASK_RESULT_DAG, 1U, output)
        == INFINOS_TASK_RESULT_OK);

    assert(memcmp(second, output, sizeof(second)) == 0);

    assert(infinos_task_result_get(
        &table, INFINOS_TASK_RESULT_QUEUE, 16U, output)
        == INFINOS_TASK_RESULT_OK);

    assert(memcmp(second, output, sizeof(second)) == 0);

    /* Null-pointer validation. */
    assert(infinos_task_result_commit(
        NULL, INFINOS_TASK_RESULT_QUEUE, 20U, first)
        == INFINOS_TASK_RESULT_INVALID);

    assert(infinos_task_result_get(
        NULL, INFINOS_TASK_RESULT_QUEUE, 1U, output)
        == INFINOS_TASK_RESULT_INVALID);

    assert(infinos_task_result_commit(
        &table, INFINOS_TASK_RESULT_QUEUE, 20U, NULL)
        == INFINOS_TASK_RESULT_INVALID);

    assert(infinos_task_result_get(
        &table, INFINOS_TASK_RESULT_QUEUE, 1U, NULL)
        == INFINOS_TASK_RESULT_INVALID);

    infinos_task_result_init(NULL);

    puts("TASK_RESULT_TEST: PASS");
    return 0;
}
