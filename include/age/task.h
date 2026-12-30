#ifndef AGE_TASK_H
#define AGE_TASK_H

#include "age/kernel_task.h"
#include "age/trace.h"

#define AGE_TASK_ABI_VERSION age_version(1, 0)

enum age_task_selector_flag {
    AGE_TASK_REQUIRE_START_TIME = 1U << 0,
};

struct age_task_selector {
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t pid;
    uint32_t flags;
    uint64_t start_time;
};

struct age_task_handle {
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t pid;
    uint32_t tgid;
    uint64_t task_va;
    uint64_t mm_va;
    uint64_t pgd_pa;
    uint64_t trace_epoch;
    uint32_t profile_version;
    uint32_t reserved;
};

_Static_assert(sizeof(struct age_task_selector) == 24U,
               "Arrogance task selector ABI changed");
_Static_assert(sizeof(struct age_task_handle) == 56U,
               "Arrogance task handle ABI changed");

age_status_t age_task_open(const struct age_trace *trace,
                               const struct age_task_selector *selector,
                               struct age_task_handle *handle_out);
age_status_t age_task_refresh(const struct age_trace *trace,
                                  const struct age_task_handle *stale_handle,
                                  struct age_task_handle *handle_out);
age_status_t age_task_validate(const struct age_trace *trace,
                                   const struct age_task_handle *handle);
age_status_t age_task_read(const struct age_trace *trace,
                               const struct age_task_handle *handle,
                               uint64_t virtual_address,
                               void *buffer,
                               size_t size);
age_status_t age_task_write(const struct age_trace *trace,
                                const struct age_task_handle *handle,
                                uint64_t virtual_address,
                                const void *buffer,
                                size_t size);

#endif
