#ifndef INFINOS_TASK_VALIDATION_H
#define INFINOS_TASK_VALIDATION_H

#include <stdint.h>
#include "task_protocol.h"

static inline infinos_status_t
infinos_validate_task(uint32_t version,
                      uint32_t label,
                      uint32_t count,
                      uint32_t task,
                      uint32_t payload)
{
    if (count > INFINOS_IPC_MAX_WORDS ||
        label != INFINOS_MSG_TASK ||
        count != INFINOS_MSG_WORDS) {
        return INFINOS_STATUS_INVALID;
    }

    if (version != INFINOS_PROTOCOL_VERSION) {
        return INFINOS_STATUS_UNSUPPORTED_VERSION;
    }

    if (task != INFINOS_TASK_ECHO) {
        return INFINOS_STATUS_DENIED;
    }

    if (payload != 42U) {
        return INFINOS_STATUS_INVALID;
    }

    return INFINOS_STATUS_OK;
}

#endif
