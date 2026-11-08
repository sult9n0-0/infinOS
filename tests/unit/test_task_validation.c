#include <stdio.h>
#include "task_validation.h"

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
    CHECK(
        infinos_validate_task(
            INFINOS_PROTOCOL_VERSION, INFINOS_MSG_TASK,
            INFINOS_MSG_WORDS, INFINOS_TASK_ECHO, 42
        ) == INFINOS_STATUS_OK,
        "valid versioned task"
    );

    CHECK(
        infinos_validate_task(
            INFINOS_PROTOCOL_VERSION, 99,
            INFINOS_MSG_WORDS, INFINOS_TASK_ECHO, 42
        ) == INFINOS_STATUS_INVALID,
        "invalid message label rejected"
    );

    CHECK(
        infinos_validate_task(
            INFINOS_PROTOCOL_VERSION, INFINOS_MSG_TASK,
            2, INFINOS_TASK_ECHO, 42
        ) == INFINOS_STATUS_INVALID,
        "incorrect message length rejected"
    );

    CHECK(
        infinos_validate_task(
            99, INFINOS_MSG_TASK,
            INFINOS_MSG_WORDS, INFINOS_TASK_ECHO, 42
        ) == INFINOS_STATUS_UNSUPPORTED_VERSION,
        "unsupported protocol version rejected"
    );

    CHECK(
        infinos_validate_task(
            INFINOS_PROTOCOL_VERSION, INFINOS_MSG_TASK,
            17, INFINOS_TASK_ECHO, 42
        ) == INFINOS_STATUS_INVALID,
        "oversized message rejected"
    );

    CHECK(
        infinos_validate_task(
            INFINOS_PROTOCOL_VERSION, INFINOS_MSG_TASK,
            INFINOS_MSG_WORDS, 99, 42
        ) == INFINOS_STATUS_DENIED,
        "unsupported task denied"
    );

    CHECK(
        infinos_validate_task(
            INFINOS_PROTOCOL_VERSION, INFINOS_MSG_TASK,
            INFINOS_MSG_WORDS, INFINOS_TASK_ECHO, 43
        ) == INFINOS_STATUS_INVALID,
        "invalid payload rejected"
    );

    return 0;
}
