#include "age/task.h"

struct age_task_reader {
    const struct age_trace *trace;
    const struct age_trace_snapshot *snapshot;
};

static age_status_t age_task_read_physical(
    void *context,
    uint64_t physical,
    void *buffer,
    size_t size)
{
    const struct age_task_reader *reader = context;

    if (!reader)
        return AGE_EINVAL;
    return age_trace_phys_read(reader->trace, reader->snapshot, physical,
                                 buffer, size);
}

static bool age_task_selector_valid(const struct age_task_selector *selector)
{
    return selector && selector->abi_version == AGE_TASK_ABI_VERSION &&
           selector->struct_size >= sizeof(*selector) && selector->pid &&
           !(selector->flags & ~AGE_TASK_REQUIRE_START_TIME) &&
           (!(selector->flags & AGE_TASK_REQUIRE_START_TIME) ||
            selector->start_time);
}

age_status_t age_task_validate(const struct age_trace *trace,
                                   const struct age_task_handle *handle)
{
    if (!trace || !handle || handle->abi_version != AGE_TASK_ABI_VERSION ||
        handle->struct_size < sizeof(*handle) || !handle->pid)
        return AGE_EINVAL;
    if (handle->trace_epoch != trace->epoch ||
        handle->profile_version != trace->profile.version)
        return AGE_ESTALE;
    if (!handle->pgd_pa || !trace->profile_loaded)
        return AGE_ESTATE;
    return AGE_OK;
}

age_status_t age_task_open(const struct age_trace *trace,
                               const struct age_task_selector *selector,
                               struct age_task_handle *handle_out)
{
    struct age_trace_snapshot snapshot;
    struct age_task_reader reader;
    struct age_kernel_process process;
    age_status_t status;

    if (!trace || !age_task_selector_valid(selector) || !handle_out)
        return AGE_EINVAL;
    if (selector->start_time &&
        (!trace->profile.clock_hz ||
         !trace->profile.offsets.task_start_boottime))
        return AGE_ENOTSUP;
    status = age_trace_snapshot_begin((struct age_trace *)trace,
                                        &snapshot);
    if (status != AGE_OK)
        return status;
    reader.trace = trace;
    reader.snapshot = &snapshot;
    status = age_kernel_find_process(
        &trace->profile, age_task_read_physical, &reader, selector->pid,
        selector->start_time, &process);
    if (status != AGE_OK) {
        (void)age_trace_snapshot_end(trace, &snapshot);
        return status;
    }
    handle_out->abi_version = AGE_TASK_ABI_VERSION;
    handle_out->struct_size = sizeof(*handle_out);
    handle_out->pid = process.pid;
    handle_out->tgid = process.tgid;
    handle_out->task_va = process.task_va;
    handle_out->mm_va = process.mm_va;
    handle_out->pgd_pa = process.pgd_pa;
    handle_out->trace_epoch = snapshot.epoch;
    handle_out->profile_version = snapshot.profile_version;
    handle_out->reserved = 0U;
    return age_trace_snapshot_end(trace, &snapshot);
}

age_status_t age_task_refresh(const struct age_trace *trace,
                                  const struct age_task_handle *stale_handle,
                                  struct age_task_handle *handle_out)
{
    struct age_task_selector selector;

    if (!stale_handle || stale_handle->abi_version != AGE_TASK_ABI_VERSION ||
        stale_handle->struct_size < sizeof(*stale_handle))
        return AGE_EINVAL;
    selector.abi_version = AGE_TASK_ABI_VERSION;
    selector.struct_size = sizeof(selector);
    selector.pid = stale_handle->pid;
    selector.flags = 0U;
    selector.start_time = 0U;
    return age_task_open(trace, &selector, handle_out);
}

age_status_t age_task_read(const struct age_trace *trace,
                               const struct age_task_handle *handle,
                               uint64_t virtual_address,
                               void *buffer,
                               size_t size)
{
    age_status_t status = age_task_validate(trace, handle);

    if (status != AGE_OK)
        return status;
    return age_trace_read_virtual(trace, NULL, handle->pgd_pa,
                                    virtual_address, buffer, size);
}

age_status_t age_task_write(const struct age_trace *trace,
                                const struct age_task_handle *handle,
                                uint64_t virtual_address,
                                const void *buffer,
                                size_t size)
{
    age_status_t status = age_task_validate(trace, handle);

    if (status != AGE_OK)
        return status;
    return age_trace_write_virtual(trace, NULL, handle->pgd_pa,
                                     virtual_address, buffer, size);
}
