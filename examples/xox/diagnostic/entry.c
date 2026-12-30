#include "age/xox_format.h"

extern const uint8_t _binary_profile_bin_start[];
extern const uint8_t _binary_profile_bin_end[];

#ifndef AGE_DIAGNOSTIC_PID
#define AGE_DIAGNOSTIC_PID 1U
#endif

#define AGE_DIAGNOSTIC_BATCH 8U

struct age_diagnostic_state {
    const struct age_memory_ops_v1 *memory;
    age_object_handle_t snapshot;
    age_object_handle_t task;
    age_object_handle_t watch;
    age_object_handle_t subscription;
};

static struct age_diagnostic_state diagnostic;

static void age_copy(void *destination, const void *source, size_t size)
{
    uint8_t *output = destination;
    const uint8_t *input = source;
    size_t index;

    for (index = 0; index < size; ++index)
        output[index] = input[index];
}

static void age_zero(void *destination, size_t size)
{
    uint8_t *output = destination;
    size_t index;

    for (index = 0; index < size; ++index)
        output[index] = 0U;
}

static void age_close(const struct age_xox_runtime *runtime,
                        age_object_handle_t *handle)
{
    if (*handle && diagnostic.memory) {
        (void)diagnostic.memory->handle_close(runtime->context, *handle);
        *handle = AGE_OBJECT_HANDLE_INVALID;
    }
}

static void age_diagnostic_cleanup(const struct age_xox_runtime *runtime)
{
    if (!diagnostic.memory)
        return;
    age_close(runtime, &diagnostic.subscription);
    age_close(runtime, &diagnostic.watch);
    age_close(runtime, &diagnostic.task);
    if (diagnostic.snapshot) {
        (void)diagnostic.memory->snapshot_end(
            runtime->context, diagnostic.snapshot);
        diagnostic.snapshot = AGE_OBJECT_HANDLE_INVALID;
    }
    diagnostic.memory = NULL;
}

static age_status_t age_diagnostic_regions(
    const struct age_xox_runtime *runtime,
    uint64_t *watch_address_out,
    uint64_t *watch_size_out)
{
    struct age_memory_region regions[AGE_DIAGNOSTIC_BATCH];
    struct age_page_mapping mapping;
    age_object_handle_t cursor = AGE_OBJECT_HANDLE_INVALID;
    uint8_t byte;
    uint32_t batches;
    age_status_t status = AGE_ENOENT;

    for (batches = 0; batches < 128U; ++batches) {
        uint32_t count = 0;
        uint32_t index;

        status = diagnostic.memory->memory_regions(
            runtime->context, diagnostic.snapshot, diagnostic.task, &cursor,
            regions, AGE_DIAGNOSTIC_BATCH, &count);
        if (status != AGE_OK && status != AGE_ENOENT)
            break;
        for (index = 0; index < count; ++index) {
            uint64_t available;

            if (regions[index].end <= regions[index].start)
                continue;
            age_zero(&mapping, sizeof(mapping));
            if (diagnostic.memory->vaddr_to_paddr(
                    runtime->context, diagnostic.snapshot, diagnostic.task,
                    regions[index].start, &mapping) != AGE_OK)
                continue;
            if (diagnostic.memory->task_read(
                    runtime->context, diagnostic.snapshot, diagnostic.task,
                    regions[index].start, &byte, sizeof(byte)) != AGE_OK)
                continue;
            available = regions[index].end - regions[index].start;
            *watch_address_out = regions[index].start;
            *watch_size_out = available < 64U ? available : 64U;
            status = AGE_OK;
            break;
        }
        for (index = 0; index < count; ++index)
            age_close(runtime, &regions[index].vma);
        if (status == AGE_OK || !count)
            break;
    }
    age_close(runtime, &cursor);
    return status;
}

static age_status_t age_diagnostic_modules(
    const struct age_xox_runtime *runtime)
{
    struct age_module_info modules[AGE_DIAGNOSTIC_BATCH];
    age_object_handle_t cursor = AGE_OBJECT_HANDLE_INVALID;
    uint32_t count = 0;
    uint32_t index;
    age_status_t status;

    status = diagnostic.memory->module_iterate(
        runtime->context, diagnostic.snapshot, &cursor, modules,
        AGE_DIAGNOSTIC_BATCH, &count);
    if (status == AGE_OK && !count)
        status = AGE_ENOENT;
    for (index = 0; index < count; ++index)
        age_close(runtime, &modules[index].module);
    age_close(runtime, &cursor);
    return status;
}

static age_status_t age_diagnostic_start(
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id)
{
    struct age_kernel_profile profile;
    struct age_task_selector selector;
    struct age_task_info task_info;
    struct age_memory_watch_request watch;
    struct age_event_subscription_request subscription;
    struct age_event events[4];
    const struct age_scheduler_ops_v1 *scheduler;
    const struct age_uuid memory_uuid = AGE_MEMORY_INTERFACE_UUID_INIT;
    const struct age_uuid scheduler_uuid =
        AGE_SCHEDULER_INTERFACE_UUID_INIT;
    const void *interface = NULL;
    uint64_t watch_address;
    uint64_t watch_size;
    uint64_t dropped = 0;
    uint32_t event_count = 0;
    size_t profile_size;
    age_status_t status;

    age_diagnostic_cleanup(runtime);
    status = runtime->query_interface(
        runtime->context, &memory_uuid, AGE_MEMORY_INTERFACE_VERSION,
        &interface);
    if (status != AGE_OK)
        return status;
    diagnostic.memory = interface;
    if (!diagnostic.memory ||
        diagnostic.memory->struct_size != sizeof(*diagnostic.memory) ||
        !diagnostic.memory->kernel_profile_install ||
        !diagnostic.memory->snapshot_begin ||
        !diagnostic.memory->snapshot_end || !diagnostic.memory->task_open ||
        !diagnostic.memory->task_read ||
        !diagnostic.memory->memory_regions ||
        !diagnostic.memory->module_iterate ||
        !diagnostic.memory->vaddr_to_paddr ||
        !diagnostic.memory->memory_watch ||
        !diagnostic.memory->event_subscribe ||
        !diagnostic.memory->event_poll || !diagnostic.memory->handle_close) {
        diagnostic.memory = NULL;
        return AGE_EVERSION;
    }
    interface = NULL;
    status = runtime->query_interface(
        runtime->context, &scheduler_uuid,
        AGE_SCHEDULER_INTERFACE_VERSION, &interface);
    scheduler = interface;
    if (status != AGE_OK || !scheduler ||
        scheduler->struct_size != sizeof(*scheduler) ||
        !scheduler->async_submit_priority) {
        diagnostic.memory = NULL;
        return status == AGE_OK ? AGE_EVERSION : status;
    }
    profile_size = (size_t)(_binary_profile_bin_end -
                            _binary_profile_bin_start);
    if (profile_size != sizeof(profile))
        return AGE_ECORRUPT;
    age_copy(&profile, _binary_profile_bin_start, sizeof(profile));
    status = diagnostic.memory->kernel_profile_install(
        runtime->context, &profile);
    if (status != AGE_OK)
        return status;
    status = diagnostic.memory->snapshot_begin(
        runtime->context, &diagnostic.snapshot);
    if (status != AGE_OK)
        return status;
    age_zero(&selector, sizeof(selector));
    selector.abi_version = AGE_TASK_ABI_VERSION;
    selector.struct_size = sizeof(selector);
    selector.pid = AGE_DIAGNOSTIC_PID;
    age_zero(&task_info, sizeof(task_info));
    status = diagnostic.memory->task_open(
        runtime->context, diagnostic.snapshot, &selector, &diagnostic.task,
        &task_info);
    if (status != AGE_OK)
        goto fail;
    status = age_diagnostic_regions(runtime, &watch_address, &watch_size);
    if (status != AGE_OK)
        goto fail;
    status = age_diagnostic_modules(runtime);
    if (status != AGE_OK)
        goto fail;
    age_zero(&watch, sizeof(watch));
    watch.abi_version = AGE_API_ABI_VERSION;
    watch.struct_size = sizeof(watch);
    watch.task = diagnostic.task;
    watch.virtual_address = watch_address;
    watch.size = watch_size;
    status = diagnostic.memory->memory_watch(
        runtime->context, diagnostic.snapshot, &watch, &diagnostic.watch);
    if (status != AGE_OK)
        goto fail;
    age_zero(&subscription, sizeof(subscription));
    subscription.abi_version = AGE_API_ABI_VERSION;
    subscription.struct_size = sizeof(subscription);
    subscription.event_mask = AGE_EVENT_MASK_ALL;
    status = diagnostic.memory->event_subscribe(
        runtime->context, &subscription, &diagnostic.subscription);
    if (status != AGE_OK)
        goto fail;
    status = diagnostic.memory->event_poll(
        runtime->context, diagnostic.snapshot, diagnostic.subscription,
        events, 4U, &event_count, &dropped);
    if (status != AGE_OK)
        goto fail;
    return runtime->heartbeat(runtime->context, module_id);

fail:
    age_diagnostic_cleanup(runtime);
    return status;
}

__attribute__((section(".text.entry")))
age_status_t age_xox_entry(
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id,
    uint32_t event,
    const void *payload,
    size_t payload_size)
{
    size_t required_size = offsetof(struct age_xox_runtime,
                                    query_interface) +
                           sizeof(runtime->query_interface);

    (void)payload;
    (void)payload_size;
    if (!runtime || runtime->abi_version != AGE_XOX_ABI_VERSION ||
        runtime->struct_size < required_size || !module_id ||
        !runtime->query_interface || !runtime->heartbeat)
        return AGE_EINVAL;
    if (event == AGE_XOX_START)
        return age_diagnostic_start(runtime, module_id);
    if (event == AGE_XOX_STOP || event == AGE_XOX_FINI) {
        age_diagnostic_cleanup(runtime);
        return AGE_OK;
    }
    return AGE_OK;
}
