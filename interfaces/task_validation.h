#ifndef INFINOS_TASK_VALIDATION_H
#define INFINOS_TASK_VALIDATION_H

#include <stdint.h>
#include "task_protocol.h"

static inline uint32_t
infinos_validate_task(uint32_t label, uint32_t count,
                      uint32_t task, uint32_t payload)
{
    if (label != INFINOS_MSG_TASK || count != INFINOS_MSG_WORDS) {
        return INFINOS_STATUS_INVALID;
    }

    if (task != INFINOS_TASK_ECHO) {
        return INFINOS_STATUS_DENIED;
    }

    if (payload != 42) {
        return INFINOS_STATUS_INVALID;
    }

    return INFINOS_STATUS_OK;
}

#endif
