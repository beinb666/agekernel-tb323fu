#include "age/api.h"

#define AGE_API_DEFAULT_RESOURCES 128U
#define AGE_API_DEFAULT_EVENTS 256U
#define AGE_API_HANDLE_NAMESPACE (1ULL << 63)
#define AGE_API_HASH_OFFSET 1469598103934665603ULL
#define AGE_API_HASH_PRIME 1099511628211ULL
#define AGE_API_HASH_CHUNK 256U

enum age_api_resource_type {
    AGE_API_RESOURCE_SNAPSHOT = 1,
    AGE_API_RESOURCE_REGION_CURSOR,
    AGE_API_RESOURCE_MODULE_CURSOR,
    AGE_API_RESOURCE_WATCH,
    AGE_API_RESOURCE_SUBSCRIPTION,
};

struct age_api_watch {
    age_object_handle_t task;
    uint64_t virtual_address;
    uint64_t size;
    uint64_t hash;
    age_status_t last_status;
    uint8_t available;
};

struct age_api_resource {
    age_module_id_t owner;
    uint32_t generation;
    uint16_t type;
    uint16_t in_use;
    union {
        struct age_trace_snapshot snapshot;
        struct {
            age_object_handle_t mm;
            age_object_handle_t cursor;
        } regions;
        age_object_handle_t module_cursor;
        struct age_api_watch watch;
        struct {
            uint64_t mask;
            uint64_t next_sequence;
        } subscription;
    } value;
};

struct age_api_event_record {
    age_module_id_t owner;
    struct age_event event;
};

struct age_api {
    struct age_trace *trace;
    struct age_model *model;
    struct age_model_allocator allocator;
    struct age_api_resource *resources;
    struct age_api_event_record *events;
    uint32_t resource_capacity;
    uint32_t event_capacity;
    uint32_t max_watch_size;
    uint32_t next_generation;
    uint64_t next_event_sequence;
};

static void age_api_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size--)
        *bytes++ = 0U;
}

static bool age_api_size(uint32_t count, size_t item_size, size_t *result)
{
    if (!result || (count && item_size > SIZE_MAX / count))
        return false;
    *result = (size_t)count * item_size;
    return true;
}

static uint32_t age_api_next_generation(struct age_api *api)
{
    api->next_generation = (api->next_generation + 1U) & 0x7fffffffU;
    if (!api->next_generation)
        api->next_generation = 1U;
    return api->next_generation;
}

static age_object_handle_t age_api_resource_handle(uint32_t index,
                                                       uint32_t generation)
{
    return AGE_API_HANDLE_NAMESPACE | ((uint64_t)generation << 32) |
           ((uint64_t)index + 1U);
}

static struct age_api_resource *age_api_resource_allocate(
    struct age_api *api,
    age_module_id_t owner,
    uint16_t type,
    age_object_handle_t *handle_out)
{
    uint32_t index;

    if (!api || !owner || !type || !handle_out)
        return NULL;
    for (index = 0; index < api->resource_capacity; ++index) {
        struct age_api_resource *resource = &api->resources[index];

        if (resource->in_use)
            continue;
        age_api_zero(resource, sizeof(*resource));
        resource->owner = owner;
        resource->generation = age_api_next_generation(api);
        resource->type = type;
        resource->in_use = 1U;
        *handle_out = age_api_resource_handle(index, resource->generation);
        return resource;
    }
    return NULL;
}

static struct age_api_resource *age_api_resource_get(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t handle,
    uint16_t type)
{
    struct age_api_resource *resource;
    uint32_t index;
    uint32_t generation;

    if (!api || !owner || !(handle & AGE_API_HANDLE_NAMESPACE))
        return NULL;
    index = (uint32_t)handle;
    generation = (uint32_t)((handle >> 32) & 0x7fffffffU);
    if (!index || index > api->resource_capacity || !generation)
        return NULL;
    resource = &api->resources[index - 1U];
    if (!resource->in_use || resource->owner != owner ||
        resource->generation != generation ||
        (type && resource->type != type))
        return NULL;
    return resource;
}

static const struct age_trace_snapshot *age_api_snapshot(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t handle,
    age_status_t *status_out)
{
    struct age_api_resource *resource;

    if (!status_out)
        return NULL;
    if (!handle) {
        *status_out = AGE_OK;
        return NULL;
    }
    resource = age_api_resource_get(api, owner, handle,
                                      AGE_API_RESOURCE_SNAPSHOT);
    if (!resource) {
        *status_out = AGE_EINVAL;
        return NULL;
    }
    *status_out = age_trace_phys_read(
        api->trace, &resource->value.snapshot,
        api->trace->profile.physical_start, NULL, 0U);
    if (*status_out != AGE_OK)
        return NULL;
    *status_out = AGE_OK;
    return &resource->value.snapshot;
}

static void age_api_resource_release(struct age_api *api,
                                       struct age_api_resource *resource)
{
    if (!api || !resource || !resource->in_use)
        return;
    if (resource->type == AGE_API_RESOURCE_SNAPSHOT) {
        (void)age_trace_snapshot_end(api->trace, &resource->value.snapshot);
    } else if (resource->type == AGE_API_RESOURCE_REGION_CURSOR) {
        (void)age_model_handle_close(api->model, resource->owner,
                                       resource->value.regions.cursor);
        (void)age_model_handle_close(api->model, resource->owner,
                                       resource->value.regions.mm);
    } else if (resource->type == AGE_API_RESOURCE_MODULE_CURSOR) {
        (void)age_model_handle_close(api->model, resource->owner,
                                       resource->value.module_cursor);
    }
    age_api_zero(resource, sizeof(*resource));
}

void age_api_default_config(struct age_api_config *config)
{
    if (!config)
        return;
    age_api_zero(config, sizeof(*config));
    config->abi_version = AGE_API_ABI_VERSION;
    config->struct_size = sizeof(*config);
    config->max_model_objects = 256U;
    config->max_resources = AGE_API_DEFAULT_RESOURCES;
    config->event_capacity = AGE_API_DEFAULT_EVENTS;
    config->max_watch_size = AGE_API_DEFAULT_MAX_WATCH_SIZE;
}

age_status_t age_api_create(
    struct age_trace *trace,
    const struct age_model_allocator *allocator,
    const struct age_api_config *config,
    struct age_api **api_out)
{
    struct age_api_config default_config;
    struct age_model_config model_config;
    struct age_api *api;
    size_t resource_bytes;
    size_t event_bytes;
    age_status_t status;

    if (!trace || !allocator || !allocator->alloc || !allocator->free ||
        !api_out)
        return AGE_EINVAL;
    if (!config) {
        age_api_default_config(&default_config);
        config = &default_config;
    }
    if (config->abi_version != AGE_API_ABI_VERSION ||
        config->struct_size < sizeof(*config) || !config->max_model_objects ||
        !config->max_resources || !config->event_capacity ||
        !config->max_watch_size ||
        config->max_watch_size > trace->policy.max_transfer ||
        !age_api_size(config->max_resources,
                        sizeof(struct age_api_resource), &resource_bytes) ||
        !age_api_size(config->event_capacity,
                        sizeof(struct age_api_event_record), &event_bytes))
        return AGE_EINVAL;
    api = allocator->alloc(allocator->context, sizeof(*api), sizeof(void *));
    if (!api)
        return AGE_ENOMEM;
    age_api_zero(api, sizeof(*api));
    api->resources = allocator->alloc(allocator->context, resource_bytes,
                                      sizeof(void *));
    api->events = allocator->alloc(allocator->context, event_bytes,
                                   sizeof(void *));
    if (!api->resources || !api->events) {
        if (api->events)
            allocator->free(allocator->context, api->events, event_bytes);
        if (api->resources)
            allocator->free(allocator->context, api->resources,
                            resource_bytes);
        allocator->free(allocator->context, api, sizeof(*api));
        return AGE_ENOMEM;
    }
    age_api_zero(api->resources, resource_bytes);
    age_api_zero(api->events, event_bytes);
    api->trace = trace;
    api->allocator = *allocator;
    api->resource_capacity = config->max_resources;
    api->event_capacity = config->event_capacity;
    api->max_watch_size = config->max_watch_size;
    api->next_event_sequence = 1U;
    age_model_default_config(&model_config);
    model_config.max_objects = config->max_model_objects;
    status = age_model_create(trace, allocator, &model_config, &api->model);
    if (status != AGE_OK) {
        allocator->free(allocator->context, api->events, event_bytes);
        allocator->free(allocator->context, api->resources, resource_bytes);
        allocator->free(allocator->context, api, sizeof(*api));
        return status;
    }
    *api_out = api;
    return AGE_OK;
}

void age_api_destroy(struct age_api *api)
{
    struct age_model_allocator allocator;
    size_t resource_bytes;
    size_t event_bytes;
    uint32_t index;

    if (!api)
        return;
    allocator = api->allocator;
    resource_bytes = (size_t)api->resource_capacity *
                     sizeof(struct age_api_resource);
    event_bytes = (size_t)api->event_capacity *
                  sizeof(struct age_api_event_record);
    for (index = 0; index < api->resource_capacity; ++index)
        age_api_resource_release(api, &api->resources[index]);
    age_model_destroy(api->model);
    age_api_zero(api->resources, resource_bytes);
    age_api_zero(api->events, event_bytes);
    allocator.free(allocator.context, api->resources, resource_bytes);
    allocator.free(allocator.context, api->events, event_bytes);
    age_api_zero(api, sizeof(*api));
    allocator.free(allocator.context, api, sizeof(*api));
}

age_status_t age_api_snapshot_begin(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t *snapshot_out)
{
    struct age_api_resource *resource;
    age_object_handle_t handle;
    age_status_t status;

    if (!api || !owner || !snapshot_out)
        return AGE_EINVAL;
    resource = age_api_resource_allocate(
        api, owner, AGE_API_RESOURCE_SNAPSHOT, &handle);
    if (!resource)
        return AGE_ENOSPC;
    status = age_trace_snapshot_begin(api->trace, &resource->value.snapshot);
    if (status != AGE_OK) {
        age_api_zero(resource, sizeof(*resource));
        return status;
    }
    *snapshot_out = handle;
    return AGE_OK;
}

age_status_t age_api_snapshot_end(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot)
{
    struct age_api_resource *resource = age_api_resource_get(
        api, owner, snapshot, AGE_API_RESOURCE_SNAPSHOT);
    age_status_t status;

    if (!resource)
        return AGE_EINVAL;
    status = age_trace_snapshot_end(api->trace, &resource->value.snapshot);
    age_api_zero(resource, sizeof(*resource));
    return status;
}

age_status_t age_api_task_open(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    const struct age_task_selector *selector,
    age_object_handle_t *task_out,
    struct age_task_info *info_out)
{
    age_status_t status;
    const struct age_trace_snapshot *trace_snapshot =
        age_api_snapshot(api, owner, snapshot, &status);

    if (status != AGE_OK)
        return status;
    return age_model_task_open(api->model, owner, trace_snapshot, selector,
                                 task_out, info_out);
}

age_status_t age_api_task_read(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    void *buffer,
    size_t size)
{
    age_status_t status;
    const struct age_trace_snapshot *trace_snapshot =
        age_api_snapshot(api, owner, snapshot, &status);

    if (status != AGE_OK)
        return status;
    return age_model_task_read(api->model, owner, trace_snapshot, task,
                                 virtual_address, buffer, size);
}

age_status_t age_api_task_write(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    const void *buffer,
    size_t size)
{
    age_status_t status;
    const struct age_trace_snapshot *trace_snapshot =
        age_api_snapshot(api, owner, snapshot, &status);

    if (status != AGE_OK)
        return status;
    return age_model_task_write(api->model, owner, trace_snapshot, task,
                                  virtual_address, buffer, size);
}

age_status_t age_api_memory_regions(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t task,
    age_object_handle_t *cursor,
    struct age_memory_region *regions,
    uint32_t capacity,
    uint32_t *count_out)
{
    struct age_api_resource *resource;
    const struct age_trace_snapshot *trace_snapshot;
    age_status_t status;

    if (!api || !owner || !task || !cursor)
        return AGE_EINVAL;
    trace_snapshot = age_api_snapshot(api, owner, snapshot, &status);
    if (status != AGE_OK)
        return status;
    if (!*cursor) {
        age_object_handle_t mm;
        age_object_handle_t model_cursor;
        age_object_handle_t api_cursor;

        status = age_model_mm_open(api->model, owner, trace_snapshot, task,
                                     &mm, NULL);
        if (status != AGE_OK)
            return status;
        status = age_model_regions_begin(api->model, owner, trace_snapshot,
                                           mm, &model_cursor);
        if (status != AGE_OK) {
            (void)age_model_handle_close(api->model, owner, mm);
            return status;
        }
        resource = age_api_resource_allocate(
            api, owner, AGE_API_RESOURCE_REGION_CURSOR, &api_cursor);
        if (!resource) {
            (void)age_model_handle_close(api->model, owner, model_cursor);
            (void)age_model_handle_close(api->model, owner, mm);
            return AGE_ENOSPC;
        }
        resource->value.regions.mm = mm;
        resource->value.regions.cursor = model_cursor;
        *cursor = api_cursor;
    } else {
        resource = age_api_resource_get(
            api, owner, *cursor, AGE_API_RESOURCE_REGION_CURSOR);
        if (!resource)
            return AGE_EINVAL;
    }
    return age_model_regions_next(
        api->model, owner, trace_snapshot, resource->value.regions.cursor,
        regions, capacity, count_out);
}

age_status_t age_api_module_find(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    const char *name,
    age_object_handle_t *module_out,
    struct age_module_info *info_out)
{
    age_status_t status;
    const struct age_trace_snapshot *trace_snapshot =
        age_api_snapshot(api, owner, snapshot, &status);

    if (status != AGE_OK)
        return status;
    return age_model_module_find(api->model, owner, trace_snapshot, name,
                                   module_out, info_out);
}

age_status_t age_api_module_iterate(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t *cursor,
    struct age_module_info *modules,
    uint32_t capacity,
    uint32_t *count_out)
{
    struct age_api_resource *resource;
    const struct age_trace_snapshot *trace_snapshot;
    age_status_t status;

    if (!api || !owner || !cursor)
        return AGE_EINVAL;
    trace_snapshot = age_api_snapshot(api, owner, snapshot, &status);
    if (status != AGE_OK)
        return status;
    if (!*cursor) {
        age_object_handle_t model_cursor;
        age_object_handle_t api_cursor;

        status = age_model_modules_begin(api->model, owner, trace_snapshot,
                                           &model_cursor);
        if (status != AGE_OK)
            return status;
        resource = age_api_resource_allocate(
            api, owner, AGE_API_RESOURCE_MODULE_CURSOR, &api_cursor);
        if (!resource) {
            (void)age_model_handle_close(api->model, owner, model_cursor);
            return AGE_ENOSPC;
        }
        resource->value.module_cursor = model_cursor;
        *cursor = api_cursor;
    } else {
        resource = age_api_resource_get(
            api, owner, *cursor, AGE_API_RESOURCE_MODULE_CURSOR);
        if (!resource)
            return AGE_EINVAL;
    }
    return age_model_modules_next(api->model, owner, trace_snapshot,
                                    resource->value.module_cursor, modules,
                                    capacity, count_out);
}

age_status_t age_api_vaddr_to_paddr(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    struct age_page_mapping *mapping_out)
{
    age_status_t status;
    const struct age_trace_snapshot *trace_snapshot =
        age_api_snapshot(api, owner, snapshot, &status);

    if (status != AGE_OK)
        return status;
    return age_model_vaddr_to_paddr(api->model, owner, trace_snapshot, task,
                                     virtual_address, mapping_out);
}

static age_status_t age_api_watch_hash(
    struct age_api *api,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    const struct age_api_watch *watch,
    uint64_t *hash_out)
{
    uint8_t buffer[AGE_API_HASH_CHUNK];
    uint64_t address = watch->virtual_address;
    uint64_t remaining = watch->size;
    uint64_t hash = AGE_API_HASH_OFFSET;

    while (remaining) {
        size_t chunk = remaining > sizeof(buffer) ? sizeof(buffer)
                                                  : (size_t)remaining;
        size_t index;
        age_status_t status = age_model_task_read(
            api->model, owner, snapshot, watch->task, address, buffer, chunk);

        if (status != AGE_OK)
            return status;
        for (index = 0; index < chunk; ++index) {
            hash ^= buffer[index];
            hash *= AGE_API_HASH_PRIME;
        }
        address += chunk;
        remaining -= chunk;
    }
    *hash_out = hash;
    return AGE_OK;
}

age_status_t age_api_memory_watch(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    const struct age_memory_watch_request *request,
    age_object_handle_t *watch_out)
{
    struct age_api_resource *resource;
    const struct age_trace_snapshot *trace_snapshot;
    age_object_handle_t handle;
    uint64_t hash;
    age_status_t status;

    if (!api || !owner || !request || !watch_out ||
        request->abi_version != AGE_API_ABI_VERSION ||
        request->struct_size < sizeof(*request) || !request->task ||
        !request->size || request->size > api->max_watch_size ||
        request->flags ||
        request->virtual_address > UINT64_MAX - (request->size - 1U))
        return AGE_EINVAL;
    trace_snapshot = age_api_snapshot(api, owner, snapshot, &status);
    if (status != AGE_OK)
        return status;
    resource = age_api_resource_allocate(api, owner,
                                           AGE_API_RESOURCE_WATCH, &handle);
    if (!resource)
        return AGE_ENOSPC;
    resource->value.watch.task = request->task;
    resource->value.watch.virtual_address = request->virtual_address;
    resource->value.watch.size = request->size;
    status = age_api_watch_hash(api, owner, trace_snapshot,
                                  &resource->value.watch, &hash);
    if (status != AGE_OK) {
        age_api_zero(resource, sizeof(*resource));
        return status;
    }
    resource->value.watch.hash = hash;
    resource->value.watch.last_status = AGE_OK;
    resource->value.watch.available = 1U;
    *watch_out = handle;
    return AGE_OK;
}

age_status_t age_api_event_subscribe(
    struct age_api *api,
    age_module_id_t owner,
    const struct age_event_subscription_request *request,
    age_object_handle_t *subscription_out)
{
    struct age_api_resource *resource;
    age_object_handle_t handle;

    if (!api || !owner || !request || !subscription_out ||
        request->abi_version != AGE_API_ABI_VERSION ||
        request->struct_size < sizeof(*request) || !request->event_mask ||
        (request->event_mask & ~AGE_EVENT_MASK_ALL))
        return AGE_EINVAL;
    resource = age_api_resource_allocate(
        api, owner, AGE_API_RESOURCE_SUBSCRIPTION, &handle);
    if (!resource)
        return AGE_ENOSPC;
    resource->value.subscription.mask = request->event_mask;
    resource->value.subscription.next_sequence = api->next_event_sequence;
    *subscription_out = handle;
    return AGE_OK;
}

static uint64_t age_api_event_mask(uint32_t type)
{
    if (!type || type > AGE_EVENT_MEMORY_RECOVERED)
        return 0U;
    return 1ULL << (type - 1U);
}

static void age_api_event_push(struct age_api *api,
                                 age_module_id_t owner,
                                 age_object_handle_t watch_handle,
                                 const struct age_api_watch *watch,
                                 uint32_t type,
                                 age_status_t status,
                                 uint64_t previous_hash,
                                 uint64_t current_hash)
{
    uint64_t sequence = api->next_event_sequence++;
    struct age_api_event_record *record =
        &api->events[(sequence - 1U) % api->event_capacity];

    age_api_zero(record, sizeof(*record));
    record->owner = owner;
    record->event.abi_version = AGE_API_ABI_VERSION;
    record->event.struct_size = sizeof(record->event);
    record->event.sequence = sequence;
    record->event.type = type;
    record->event.watch = watch_handle;
    record->event.task = watch->task;
    record->event.virtual_address = watch->virtual_address;
    record->event.size = watch->size;
    record->event.previous_hash = previous_hash;
    record->event.current_hash = current_hash;
    record->event.trace_epoch = api->trace->epoch;
    record->event.status = status;
}

static void age_api_poll_watches(
    struct age_api *api,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot)
{
    uint32_t index;

    for (index = 0; index < api->resource_capacity; ++index) {
        struct age_api_resource *resource = &api->resources[index];
        struct age_api_watch *watch;
        age_object_handle_t handle;
        uint64_t hash = 0U;
        age_status_t status;

        if (!resource->in_use || resource->owner != owner ||
            resource->type != AGE_API_RESOURCE_WATCH)
            continue;
        watch = &resource->value.watch;
        handle = age_api_resource_handle(index, resource->generation);
        status = age_api_watch_hash(api, owner, snapshot, watch, &hash);
        if (status != AGE_OK) {
            if (watch->available || watch->last_status != status)
                age_api_event_push(api, owner, handle, watch,
                                     AGE_EVENT_MEMORY_UNAVAILABLE, status,
                                     watch->hash, 0U);
            watch->available = 0U;
            watch->last_status = status;
            continue;
        }
        if (!watch->available) {
            age_api_event_push(api, owner, handle, watch,
                                 AGE_EVENT_MEMORY_RECOVERED, AGE_OK,
                                 watch->hash, hash);
        } else if (watch->hash != hash) {
            age_api_event_push(api, owner, handle, watch,
                                 AGE_EVENT_MEMORY_CHANGED, AGE_OK,
                                 watch->hash, hash);
        }
        watch->hash = hash;
        watch->last_status = AGE_OK;
        watch->available = 1U;
    }
}

age_status_t age_api_event_poll(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t subscription,
    struct age_event *events,
    uint32_t capacity,
    uint32_t *count_out,
    uint64_t *dropped_out)
{
    struct age_api_resource *resource = age_api_resource_get(
        api, owner, subscription, AGE_API_RESOURCE_SUBSCRIPTION);
    const struct age_trace_snapshot *trace_snapshot;
    uint64_t oldest;
    uint64_t sequence;
    uint32_t count = 0U;
    age_status_t status;

    if (!resource || (!events && capacity) || !capacity || !count_out ||
        !dropped_out)
        return AGE_EINVAL;
    trace_snapshot = age_api_snapshot(api, owner, snapshot, &status);
    if (status != AGE_OK)
        return status;
    age_api_poll_watches(api, owner, trace_snapshot);
    oldest = api->next_event_sequence > api->event_capacity
                 ? api->next_event_sequence - api->event_capacity
                 : 1U;
    *dropped_out = 0U;
    if (resource->value.subscription.next_sequence < oldest) {
        *dropped_out = oldest - resource->value.subscription.next_sequence;
        resource->value.subscription.next_sequence = oldest;
    }
    sequence = resource->value.subscription.next_sequence;
    while (sequence < api->next_event_sequence && count < capacity) {
        struct age_api_event_record *record =
            &api->events[(sequence - 1U) % api->event_capacity];

        ++sequence;
        if (record->event.sequence != sequence - 1U ||
            record->owner != owner ||
            !(resource->value.subscription.mask &
              age_api_event_mask(record->event.type)))
            continue;
        events[count++] = record->event;
    }
    resource->value.subscription.next_sequence = sequence;
    *count_out = count;
    return AGE_OK;
}

age_status_t age_api_handle_close(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t handle)
{
    struct age_api_resource *resource;

    if (!api || !owner || !handle)
        return AGE_EINVAL;
    if (!(handle & AGE_API_HANDLE_NAMESPACE))
        return age_model_handle_close(api->model, owner, handle);
    resource = age_api_resource_get(api, owner, handle, 0U);
    if (!resource)
        return AGE_EINVAL;
    age_api_resource_release(api, resource);
    return AGE_OK;
}

void age_api_release_owner(struct age_api *api, age_module_id_t owner)
{
    uint32_t index;

    if (!api || !owner)
        return;
    for (index = 0; index < api->resource_capacity; ++index) {
        if (api->resources[index].in_use &&
            api->resources[index].owner == owner)
            age_api_resource_release(api, &api->resources[index]);
    }
    age_model_release_owner(api->model, owner);
}
