#ifndef AGE_SCHEDULER_H
#define AGE_SCHEDULER_H

#include "age/types.h"

#define AGE_SCHEDULER_ABI_VERSION (1U << 16)
#define AGE_SCHEDULER_PRIORITY_MAX 7U

enum age_scheduler_policy {
    AGE_SCHEDULER_STRICT_PRIORITY_FIFO = 1,
};

#endif
