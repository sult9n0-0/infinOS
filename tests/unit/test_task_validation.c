#include <stdio.h>
#include "task_validation.h"

int main(void)
{
    if (infinos_validate_task(INFINOS_MSG_TASK, INFINOS_MSG_WORDS,
                              INFINOS_TASK_ECHO, 42) != INFINOS_STATUS_OK)
        return 1;

    if (infinos_validate_task(99, INFINOS_MSG_WORDS,
                              INFINOS_TASK_ECHO, 42) != INFINOS_STATUS_INVALID)
        return 2;

    if (infinos_validate_task(INFINOS_MSG_TASK, 99,
                              INFINOS_TASK_ECHO, 42) != INFINOS_STATUS_INVALID)
        return 3;

    if (infinos_validate_task(INFINOS_MSG_TASK, INFINOS_MSG_WORDS,
                              99, 42) != INFINOS_STATUS_DENIED)
        return 4;

    if (infinos_validate_task(INFINOS_MSG_TASK, INFINOS_MSG_WORDS,
                              INFINOS_TASK_ECHO, 43) != INFINOS_STATUS_INVALID)
        return 5;

    puts("PASS: valid task");
    puts("PASS: invalid message label rejected");
    puts("PASS: invalid message count rejected");
    puts("PASS: unsupported task denied");
    puts("PASS: invalid payload rejected");
    return 0;
}
