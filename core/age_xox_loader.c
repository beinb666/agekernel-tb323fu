#include "age_internal.h"
#include "age/xox_loader.h"

enum age_xox_loader_slot_state {
    AGE_XOX_SLOT_EMPTY = 0,
    AGE_XOX_SLOT_LOADING,
    AGE_XOX_SLOT_ACTIVE,
    AGE_XOX_SLOT_UPDATING,
    AGE_XOX_SLOT_UNLOADING,
};

struct age_xox_tracked_service {
    bool in_use;
    struct age_uuid uuid;
    uint16_t interface_major;
};

struct age_xox_tracked_patch {
    bool in_use;
    age_patch_id_t patch_id;
};

struct age_xox_loader;
struct age_xox_update_context;

struct age_xox_loader_slot {
    bool in_use;
    uint32_t state;
    age_module_id_t module_id;
    struct age_identity identity;
    char name[AGE_NAME_MAX];
    uint64_t capabilities;
    uint64_t watchdog_timeout_ns;
    uint32_t manifest_flags;
    struct age_xox_mapping mapping;
    struct age_xox_loader *loader;
    struct age_xox_update_context *update;
    struct age_xox_runtime runtime;
    struct age_xox_tracked_service *services;
    struct age_xox_tracked_patch *patches;
};

struct age_xox_loader {
    struct age_core *core;
    struct age_xox_executor_ops executor;
    uint8_t lock;
    uint32_t max_modules;
    uint32_t services_per_module;
    uint32_t patches_per_module;
    size_t max_update_state_size;
    struct age_xox_update_context *active_update;
    struct age_xox_loader_slot *slots;
    struct age_xox_tracked_service *services;
    struct age_xox_tracked_patch *patches;
};

struct age_xox_update_context {
    struct age_xox_loader_slot *old_slot;
    struct age_xox_loader_slot *candidate_slot;
    struct age_service_snapshot *service_snapshots;
    struct age_method_descriptor *snapshot_methods;
    uint32_t service_snapshot_count;
    uint32_t service_snapshot_capacity;
    void *state;
    size_t state_capacity;
    size_t state_size;
    bool old_quiesced;
    struct age_boot_ledger ledger_before;
};

static age_status_t age_xox_finish_unload(
    struct age_xox_loader *loader,
    struct age_xox_loader_slot *slot,
    bool invoke_lifecycle);

static age_status_t age_xox_loader_load_internal(
    struct age_xox_loader *loader,
    const void *blob,
    size_t blob_size,
    age_module_id_t *module_id_out,
    struct age_xox_update_context *update);

static bool age_xox_size_multiply(size_t left, size_t right,
                                    size_t *result)
{
    if (!result || (left && right > SIZE_MAX / left))
        return false;
    *result = left * right;
    return true;
}

static age_status_t age_xox_blob_snapshot(
    struct age_xox_loader *loader,
    const void *blob,
    size_t blob_size,
    void **snapshot_out)
{
    void *snapshot;

    if (!loader || !blob || !blob_size ||
        blob_size > AGE_XOX_MAX_IMAGE_SIZE || !snapshot_out)
        return AGE_EINVAL;
    snapshot = loader->core->host.alloc(loader->core->host.context,
                                        blob_size, sizeof(void *));
    if (!snapshot)
        return AGE_ENOMEM;
    age_memcpy(snapshot, blob, blob_size);
    *snapshot_out = snapshot;
    return AGE_OK;
}

static void age_xox_blob_snapshot_release(
    struct age_xox_loader *loader,
    void *snapshot,
    size_t snapshot_size)
{
    if (!loader || !snapshot || !snapshot_size)
        return;
    age_memset(snapshot, 0, snapshot_size);
    loader->core->host.free(loader->core->host.context, snapshot,
                            snapshot_size);
}

static age_status_t age_xox_loader_lock(struct age_xox_loader *loader)
{
    uint32_t spins;

    if (!loader || !loader->core ||
        !loader->core->config.quiesce_spin_limit)
        return AGE_EINVAL;
    for (spins = 0; spins < loader->core->config.quiesce_spin_limit;
         ++spins) {
        if (!__atomic_test_and_set(&loader->lock, __ATOMIC_ACQUIRE))
            return AGE_OK;
        if (loader->core->host.relax)
            loader->core->host.relax(loader->core->host.context);
    }
    __atomic_fetch_add(&loader->core->lock_timeouts, 1U, __ATOMIC_RELAXED);
    age_log_message(loader->core, 4U,
                      "lock: XOX loader acquisition timed out");
    return AGE_ETIMEOUT;
}

static void age_xox_loader_unlock(struct age_xox_loader *loader)
{
    __atomic_clear(&loader->lock, __ATOMIC_RELEASE);
}

static struct age_xox_loader_slot *age_xox_slot_find(
    struct age_xox_loader *loader,
    age_module_id_t module_id)
{
    uint32_t index;

    for (index = 0; index < loader->max_modules; ++index) {
        if (loader->slots[index].in_use &&
            loader->slots[index].module_id == module_id)
            return &loader->slots[index];
    }
    return NULL;
}

static struct age_xox_loader_slot *age_xox_slot_reserve(
    struct age_xox_loader *loader,
    struct age_xox_update_context *update)
{
    uint32_t index;

    for (index = 0; index < loader->max_modules; ++index) {
        struct age_xox_loader_slot *slot = &loader->slots[index];

        if (slot->in_use)
            continue;
        age_memset(slot->services, 0,
                     loader->services_per_module * sizeof(*slot->services));
        age_memset(slot->patches, 0,
                     loader->patches_per_module * sizeof(*slot->patches));
        slot->in_use = true;
        slot->state = AGE_XOX_SLOT_LOADING;
        slot->update = update;
        if (slot->update)
            slot->update->candidate_slot = slot;
        return slot;
    }
    return NULL;
}

static void age_xox_slot_release(struct age_xox_loader_slot *slot)
{
    struct age_xox_loader *loader = slot->loader;
    struct age_xox_runtime runtime = slot->runtime;
    struct age_xox_tracked_service *services = slot->services;
    struct age_xox_tracked_patch *patches = slot->patches;

    age_memset(slot, 0, sizeof(*slot));
    slot->loader = loader;
    slot->runtime = runtime;
    slot->services = services;
    slot->patches = patches;
}

static struct age_xox_tracked_service *age_xox_service_record(
    struct age_xox_loader *loader,
    struct age_xox_loader_slot *slot,
    const struct age_uuid *uuid,
    uint16_t interface_major,
    bool allocate)
{
    struct age_xox_tracked_service *free_record = NULL;
    uint32_t index;

    for (index = 0; index < loader->services_per_module; ++index) {
        struct age_xox_tracked_service *record = &slot->services[index];

        if (!record->in_use) {
            if (!free_record)
                free_record = record;
            continue;
        }
        if (record->interface_major == interface_major &&
            age_uuid_equal(&record->uuid, uuid))
            return record;
    }
    return allocate ? free_record : NULL;
}

static struct age_xox_tracked_patch *age_xox_patch_record(
    struct age_xox_loader *loader,
    struct age_xox_loader_slot *slot,
    age_patch_id_t patch_id,
    bool allocate)
{
    struct age_xox_tracked_patch *free_record = NULL;
    uint32_t index;

    for (index = 0; index < loader->patches_per_module; ++index) {
        struct age_xox_tracked_patch *record = &slot->patches[index];

        if (!record->in_use) {
            if (!free_record)
                free_record = record;
            continue;
        }
        if (record->patch_id == patch_id)
            return record;
    }
    return allocate ? free_record : NULL;
}

static bool age_xox_slot_accepts_new_resources(
    const struct age_xox_loader_slot *slot)
{
    return slot && (slot->state == AGE_XOX_SLOT_LOADING ||
                    slot->state == AGE_XOX_SLOT_ACTIVE);
}

static bool age_xox_update_mutation_allowed(
    const struct age_xox_loader *loader,
    const struct age_xox_loader_slot *slot)
{
    return !loader->active_update ||
           (slot && slot->update == loader->active_update);
}

static struct age_service_snapshot *age_xox_update_snapshot_find(
    struct age_xox_update_context *update,
    const struct age_uuid *uuid,
    uint16_t interface_major)
{
    uint32_t index;

    if (!update || !uuid || !interface_major)
        return NULL;
    for (index = 0; index < update->service_snapshot_count; ++index) {
        struct age_service_snapshot *snapshot =
            &update->service_snapshots[index];

        if (age_uuid_equal(&snapshot->descriptor.uuid, uuid) &&
            age_version_major(snapshot->descriptor.interface_version) ==
                interface_major)
            return snapshot;
    }
    return NULL;
}

static age_status_t age_xox_runtime_service_publish(
    void *context,
    age_module_id_t provider_module,
    const struct age_service_descriptor *descriptor,
    const struct age_method_descriptor *methods,
    uint32_t method_count)
{
    struct age_xox_loader_slot *slot = context;
    struct age_xox_loader *loader;
    struct age_xox_tracked_service *record;
    struct age_service_snapshot *snapshot;
    uint16_t interface_major;
    age_status_t status;

    if (!slot || !slot->loader || !descriptor)
        return AGE_EINVAL;
    loader = slot->loader;
    if (provider_module != slot->module_id)
        return AGE_EPERM;
    interface_major =
        age_version_major(descriptor->interface_version);
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    if (!age_xox_update_mutation_allowed(loader, slot)) {
        status = AGE_EBUSY;
        goto out;
    }
    if (!age_xox_slot_accepts_new_resources(slot)) {
        status = AGE_ESTATE;
        goto out;
    }
    record = age_xox_service_record(
        loader, slot, &descriptor->uuid, interface_major, true);
    if (!record) {
        status = AGE_ENOSPC;
        goto out;
    }
    snapshot = age_xox_update_snapshot_find(
        slot->update, &descriptor->uuid, interface_major);
    if (slot->update && !snapshot) {
        uint32_t snapshot_index =
            slot->update->service_snapshot_count;

        if (snapshot_index >= slot->update->service_snapshot_capacity) {
            status = AGE_ENOSPC;
            goto out;
        }
        snapshot = &slot->update->service_snapshots[snapshot_index];
        age_memset(snapshot, 0, sizeof(*snapshot));
        snapshot->method_capacity =
            loader->core->config.max_methods_per_service;
        snapshot->methods = slot->update->snapshot_methods +
            (size_t)snapshot_index * snapshot->method_capacity;
        status = age_service_handover(
            loader->core, slot->update->old_slot->module_id,
            provider_module, descriptor, methods, method_count, snapshot);
        if (status != AGE_OK)
            goto out;
        ++slot->update->service_snapshot_count;
    } else {
        status = age_service_publish(loader->core, provider_module,
                                       descriptor, methods, method_count);
    }
    if (status == AGE_OK && !record->in_use) {
        record->in_use = true;
        record->uuid = descriptor->uuid;
        record->interface_major =
            age_version_major(descriptor->interface_version);
    }
out:
    age_xox_loader_unlock(loader);
    return status;
}

static age_status_t age_xox_runtime_service_acquire(
    void *context,
    age_module_id_t consumer_module,
    const struct age_uuid *service_uuid,
    uint32_t minimum_version,
    struct age_service_ref *service_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    if (consumer_module != slot->module_id)
        return AGE_EPERM;
    return age_service_acquire(slot->loader->core, consumer_module,
                                 service_uuid, minimum_version, service_out);
}

static age_status_t age_xox_runtime_service_unpublish(
    void *context,
    age_module_id_t provider_module,
    const struct age_uuid *service_uuid,
    uint16_t interface_major)
{
    struct age_xox_loader_slot *slot = context;
    struct age_xox_loader *loader;
    struct age_xox_tracked_service *record;
    age_status_t status;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    loader = slot->loader;
    if (provider_module != slot->module_id)
        return AGE_EPERM;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    if (!age_xox_update_mutation_allowed(loader, slot)) {
        age_xox_loader_unlock(loader);
        return AGE_EBUSY;
    }
    if (!age_xox_slot_accepts_new_resources(slot) || slot->update) {
        age_xox_loader_unlock(loader);
        return AGE_ESTATE;
    }
    status = age_service_unpublish(loader->core, provider_module,
                                     service_uuid, interface_major);
    if (status != AGE_OK) {
        age_xox_loader_unlock(loader);
        return status;
    }
    record = age_xox_service_record(loader, slot, service_uuid,
                                      interface_major, false);
    if (record)
        age_memset(record, 0, sizeof(*record));
    age_xox_loader_unlock(loader);
    return AGE_OK;
}

static age_status_t age_xox_runtime_service_call(
    void *context,
    const struct age_service_ref *service,
    uint32_t method_id,
    const void *request,
    size_t request_size,
    void *response,
    size_t *response_size)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    if (!service || service->consumer_module != slot->module_id)
        return AGE_EPERM;
    return age_service_call(slot->loader->core, service, method_id, request,
                              request_size, response, response_size);
}

static age_status_t age_xox_runtime_agent_resolve(
    void *context,
    const struct age_agent_command *command,
    struct age_agent_response *response)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !command || !response)
        return AGE_EINVAL;
    if (!slot->loader->core->host.agent_resolve)
        return AGE_ENOTSUP;
    return slot->loader->core->host.agent_resolve(
        slot->loader->core->host.context, command, response);
}

static age_status_t age_xox_runtime_phys_read(
    void *context,
    uint64_t physical,
    void *buffer,
    size_t size)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.phys_read)
        return AGE_ENOTSUP;
    return slot->loader->core->host.phys_read(
        slot->loader->core->host.context, physical, buffer, size);
}

static age_status_t age_xox_runtime_phys_write(
    void *context,
    uint64_t physical,
    const void *buffer,
    size_t size)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.phys_write)
        return AGE_ENOTSUP;
    return slot->loader->core->host.phys_write(
        slot->loader->core->host.context, physical, buffer, size);
}

static age_status_t age_xox_runtime_translate(
    void *context,
    const struct age_arm64_pt_config *config,
    uint64_t root_physical,
    uint64_t virtual_address,
    struct age_arm64_translation *translation)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.translate)
        return AGE_ENOTSUP;
    return slot->loader->core->host.translate(
        slot->loader->core->host.context, config, root_physical,
        virtual_address, translation);
}

static age_status_t age_xox_runtime_kernel_profile_install(
    void *context,
    const struct age_kernel_profile *profile)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.kernel_profile_install)
        return AGE_ENOTSUP;
    return slot->loader->core->host.kernel_profile_install(
        slot->loader->core->host.context, profile);
}

static age_status_t age_xox_runtime_process_root(
    void *context,
    uint32_t pid,
    uint64_t process_start_time,
    uint64_t *root_physical_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.process_root)
        return AGE_ENOTSUP;
    return slot->loader->core->host.process_root(
        slot->loader->core->host.context, pid, process_start_time,
        root_physical_out);
}

static age_status_t age_xox_runtime_snapshot_begin(
    void *context, age_object_handle_t *snapshot_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_snapshot_begin)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_snapshot_begin(
        slot->loader->core->host.context, slot->module_id, snapshot_out);
}

static age_status_t age_xox_runtime_snapshot_end(
    void *context, age_object_handle_t snapshot)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_snapshot_end)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_snapshot_end(
        slot->loader->core->host.context, slot->module_id, snapshot);
}

static age_status_t age_xox_runtime_task_open(
    void *context, age_object_handle_t snapshot,
    const struct age_task_selector *selector,
    age_object_handle_t *task_out, struct age_task_info *info_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_task_open)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_task_open(
        slot->loader->core->host.context, slot->module_id, snapshot, selector,
        task_out, info_out);
}

static age_status_t age_xox_runtime_task_read(
    void *context, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    void *buffer, size_t size)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_task_read)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_task_read(
        slot->loader->core->host.context, slot->module_id, snapshot, task,
        virtual_address, buffer, size);
}

static age_status_t age_xox_runtime_task_write(
    void *context, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    const void *buffer, size_t size)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_task_write)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_task_write(
        slot->loader->core->host.context, slot->module_id, snapshot, task,
        virtual_address, buffer, size);
}

static age_status_t age_xox_runtime_memory_regions(
    void *context, age_object_handle_t snapshot,
    age_object_handle_t task, age_object_handle_t *cursor,
    struct age_memory_region *regions, uint32_t capacity,
    uint32_t *count_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_memory_regions)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_memory_regions(
        slot->loader->core->host.context, slot->module_id, snapshot, task,
        cursor, regions, capacity, count_out);
}

static age_status_t age_xox_runtime_module_find(
    void *context, age_object_handle_t snapshot, const char *name,
    age_object_handle_t *module_out, struct age_module_info *info_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_module_find)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_module_find(
        slot->loader->core->host.context, slot->module_id, snapshot, name,
        module_out, info_out);
}

static age_status_t age_xox_runtime_module_iterate(
    void *context, age_object_handle_t snapshot,
    age_object_handle_t *cursor, struct age_module_info *modules,
    uint32_t capacity, uint32_t *count_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_module_iterate)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_module_iterate(
        slot->loader->core->host.context, slot->module_id, snapshot, cursor,
        modules, capacity, count_out);
}

static age_status_t age_xox_runtime_vaddr_to_paddr(
    void *context, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    struct age_page_mapping *mapping_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_vaddr_to_paddr)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_vaddr_to_paddr(
        slot->loader->core->host.context, slot->module_id, snapshot, task,
        virtual_address, mapping_out);
}

static age_status_t age_xox_runtime_memory_watch(
    void *context, age_object_handle_t snapshot,
    const struct age_memory_watch_request *request,
    age_object_handle_t *watch_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_memory_watch)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_memory_watch(
        slot->loader->core->host.context, slot->module_id, snapshot, request,
        watch_out);
}

static age_status_t age_xox_runtime_event_subscribe(
    void *context, const struct age_event_subscription_request *request,
    age_object_handle_t *subscription_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_event_subscribe)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_event_subscribe(
        slot->loader->core->host.context, slot->module_id, request,
        subscription_out);
}

static age_status_t age_xox_runtime_event_poll(
    void *context, age_object_handle_t snapshot,
    age_object_handle_t subscription, struct age_event *events,
    uint32_t capacity, uint32_t *count_out, uint64_t *dropped_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_event_poll)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_event_poll(
        slot->loader->core->host.context, slot->module_id, snapshot,
        subscription, events, capacity, count_out, dropped_out);
}

static age_status_t age_xox_runtime_handle_close(
    void *context, age_object_handle_t handle)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !slot->loader->core ||
        !slot->loader->core->host.api_handle_close)
        return AGE_ENOTSUP;
    return slot->loader->core->host.api_handle_close(
        slot->loader->core->host.context, slot->module_id, handle);
}

static age_status_t age_xox_runtime_async_submit(
    void *context,
    const struct age_service_ref *service,
    uint32_t method_id,
    const void *request,
    size_t request_size,
    size_t response_capacity,
    age_async_ticket_t *ticket_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    if (!service || service->consumer_module != slot->module_id)
        return AGE_EPERM;
    if (!age_xox_slot_accepts_new_resources(slot))
        return AGE_ESTATE;
    return age_async_submit(slot->loader->core, service, method_id, request,
                              request_size, response_capacity, ticket_out);
}

static age_status_t age_xox_runtime_async_submit_priority(
    void *context,
    const struct age_service_ref *service,
    uint32_t method_id,
    uint32_t priority,
    const void *request,
    size_t request_size,
    size_t response_capacity,
    age_async_ticket_t *ticket_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    if (!service || service->consumer_module != slot->module_id)
        return AGE_EPERM;
    if (!age_xox_slot_accepts_new_resources(slot))
        return AGE_ESTATE;
    return age_async_submit_priority(
        slot->loader->core, service, method_id, priority, request,
        request_size, response_capacity, ticket_out);
}

static age_status_t age_xox_runtime_async_take(
    void *context,
    age_module_id_t consumer_module,
    age_async_ticket_t ticket,
    void *response,
    size_t *response_size,
    age_status_t *call_status_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    if (consumer_module != slot->module_id)
        return AGE_EPERM;
    return age_async_take(slot->loader->core, consumer_module, ticket,
                            response, response_size, call_status_out);
}

static age_status_t age_xox_runtime_patch_begin(
    void *context,
    age_module_id_t patch_module,
    const struct age_patch_manifest *manifest,
    struct age_patch_transaction *transaction)
{
    struct age_xox_loader_slot *slot = context;
    struct age_xox_loader *loader;
    age_status_t status;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    loader = slot->loader;
    if (patch_module != slot->module_id)
        return AGE_EPERM;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    if (!age_xox_update_mutation_allowed(loader, slot)) {
        status = AGE_EBUSY;
    } else if (!age_xox_slot_accepts_new_resources(slot)) {
        status = AGE_ESTATE;
    } else if (!age_xox_patch_record(loader, slot, 0, true)) {
        status = AGE_ENOSPC;
    } else {
        status = age_patch_begin(loader->core, patch_module, manifest,
                                   transaction);
    }
    age_xox_loader_unlock(loader);
    return status;
}

static age_status_t age_xox_loader_patch_commit(
    struct age_xox_loader *loader,
    struct age_patch_transaction *transaction)
{
    struct age_xox_loader_slot *slot;
    struct age_xox_tracked_patch *record;
    age_status_t status;

    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    slot = age_xox_slot_find(loader, transaction->patch_module);
    record = slot ? age_xox_patch_record(loader, slot, 0, true) : NULL;
    if (!age_xox_update_mutation_allowed(loader, slot)) {
        status = AGE_EBUSY;
    } else if (!age_xox_slot_accepts_new_resources(slot)) {
        status = AGE_ESTATE;
    } else if (!record) {
        status = AGE_ENOSPC;
    } else {
        status = age_patch_commit(transaction);
        if (status == AGE_OK) {
            record->in_use = true;
            record->patch_id = transaction->patch_id;
        }
    }
    age_xox_loader_unlock(loader);
    return status;
}

static age_status_t age_xox_runtime_patch_remove(
    void *context,
    age_patch_id_t patch_id)
{
    struct age_xox_loader_slot *slot = context;
    struct age_xox_loader *loader;
    struct age_xox_tracked_patch *record;
    age_status_t status;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    loader = slot->loader;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    if (!age_xox_update_mutation_allowed(loader, slot)) {
        age_xox_loader_unlock(loader);
        return AGE_EBUSY;
    }
    if (!age_xox_slot_accepts_new_resources(slot)) {
        age_xox_loader_unlock(loader);
        return AGE_ESTATE;
    }
    status = age_patch_remove_owned(loader->core, slot->module_id, patch_id);
    if (status != AGE_OK) {
        age_xox_loader_unlock(loader);
        return status;
    }
    record = age_xox_patch_record(loader, slot, patch_id, false);
    if (record)
        age_memset(record, 0, sizeof(*record));
    age_xox_loader_unlock(loader);
    return AGE_OK;
}

static age_status_t age_xox_runtime_heartbeat(
    void *context,
    age_module_id_t module_id)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    if (module_id != slot->module_id)
        return AGE_EPERM;
    return age_module_heartbeat(slot->loader->core, module_id);
}

static age_status_t age_xox_runtime_memory_alloc(
    void *context,
    age_module_id_t module_id,
    size_t size,
    size_t alignment,
    void **address_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !address_out)
        return AGE_EINVAL;
    if (module_id != slot->module_id)
        return AGE_EPERM;
    if (!(slot->capabilities & AGE_CAP_DYNAMIC_MEMORY))
        return AGE_EPERM;
    if (!age_xox_slot_accepts_new_resources(slot))
        return AGE_ESTATE;
    if (!slot->loader->executor.module_memory_alloc)
        return AGE_ENOTSUP;
    return slot->loader->executor.module_memory_alloc(
        slot->loader->executor.context, module_id, size, alignment,
        address_out);
}

static age_status_t age_xox_runtime_memory_free(
    void *context,
    age_module_id_t module_id,
    void *address,
    size_t size)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !address)
        return AGE_EINVAL;
    if (module_id != slot->module_id)
        return AGE_EPERM;
    if (!(slot->capabilities & AGE_CAP_DYNAMIC_MEMORY))
        return AGE_EPERM;
    if (!slot->in_use || slot->state == AGE_XOX_SLOT_EMPTY)
        return AGE_ESTATE;
    if (!slot->loader->executor.module_memory_free)
        return AGE_ENOTSUP;
    return slot->loader->executor.module_memory_free(
        slot->loader->executor.context, module_id, address, size);
}

static void age_xox_runtime_panic(
    void *context,
    const struct age_fault_report *fault)
{
    struct age_xox_loader_slot *slot = context;

    if (slot && slot->loader && (slot->capabilities & AGE_CAP_PANIC))
        age_core_panic(slot->loader->core, fault);
}

static age_status_t age_xox_runtime_patch_stage(
    void *context,
    struct age_patch_transaction *transaction,
    const struct age_patch_operation *operation)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !transaction || transaction->patch_module != slot->module_id)
        return AGE_EPERM;
    return age_patch_stage(transaction, operation);
}

static age_status_t age_xox_runtime_patch_commit_dispatch(
    void *context,
    struct age_patch_transaction *transaction)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader || !transaction || !transaction->core)
        return AGE_EINVAL;
    if (transaction->patch_module != slot->module_id)
        return AGE_EPERM;
    return age_xox_loader_patch_commit(slot->loader, transaction);
}

static age_status_t age_xox_runtime_process_self(
    void *context,
    age_process_id_t *process_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_process_self(slot->loader->core, slot->module_id,
                              process_out);
}

static age_status_t age_xox_runtime_process_info(
    void *context,
    age_process_id_t process,
    struct age_process_info *info_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_process_get_info(slot->loader->core, slot->module_id,
                                  process, info_out);
}

static age_status_t age_xox_runtime_thread_create(
    void *context,
    uintptr_t entry,
    uintptr_t user_context,
    uint32_t priority,
    age_thread_id_t *thread_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    if (!age_xox_slot_accepts_new_resources(slot))
        return AGE_ESTATE;
    return age_thread_create(slot->loader->core, slot->module_id, entry,
                               user_context, priority, thread_out);
}

static age_status_t age_xox_runtime_thread_info(
    void *context,
    age_thread_id_t thread,
    struct age_thread_info *info_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_thread_get_info(slot->loader->core, slot->module_id,
                                 thread, info_out);
}

static age_status_t age_xox_runtime_thread_yield(
    void *context,
    age_thread_id_t thread)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_thread_yield(slot->loader->core, slot->module_id, thread);
}

static age_status_t age_xox_runtime_thread_sleep(
    void *context,
    age_thread_id_t thread,
    uint64_t delay_ns)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_thread_sleep(slot->loader->core, slot->module_id, thread,
                              delay_ns);
}

static age_status_t age_xox_runtime_thread_park(
    void *context,
    age_thread_id_t thread,
    uint64_t wait_key)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_thread_park(slot->loader->core, slot->module_id, thread,
                             wait_key);
}

static age_status_t age_xox_runtime_thread_unpark(
    void *context,
    uint64_t wait_key,
    uint32_t count,
    uint32_t *woken_out)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_thread_unpark(slot->loader->core, slot->module_id,
                               wait_key, count, woken_out);
}

static age_status_t age_xox_runtime_thread_exit(
    void *context,
    age_thread_id_t thread,
    age_status_t status)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_thread_exit(slot->loader->core, slot->module_id, thread,
                             status);
}

static age_status_t age_xox_runtime_process_handle_close(
    void *context,
    uint64_t handle)
{
    struct age_xox_loader_slot *slot = context;

    if (!slot || !slot->loader)
        return AGE_EINVAL;
    return age_process_handle_close(slot->loader->core, slot->module_id,
                                      handle);
}

static const struct age_memory_ops_v1 age_xox_memory_ops_v1 = {
    .abi_version = AGE_MEMORY_INTERFACE_VERSION,
    .struct_size = sizeof(struct age_memory_ops_v1),
    .phys_read = age_xox_runtime_phys_read,
    .phys_write = age_xox_runtime_phys_write,
    .translate = age_xox_runtime_translate,
    .kernel_profile_install = age_xox_runtime_kernel_profile_install,
    .process_root = age_xox_runtime_process_root,
    .snapshot_begin = age_xox_runtime_snapshot_begin,
    .snapshot_end = age_xox_runtime_snapshot_end,
    .task_open = age_xox_runtime_task_open,
    .task_read = age_xox_runtime_task_read,
    .task_write = age_xox_runtime_task_write,
    .memory_regions = age_xox_runtime_memory_regions,
    .module_find = age_xox_runtime_module_find,
    .module_iterate = age_xox_runtime_module_iterate,
    .vaddr_to_paddr = age_xox_runtime_vaddr_to_paddr,
    .memory_watch = age_xox_runtime_memory_watch,
    .event_subscribe = age_xox_runtime_event_subscribe,
    .event_poll = age_xox_runtime_event_poll,
    .handle_close = age_xox_runtime_handle_close,
};

static const struct age_scheduler_ops_v1 age_xox_scheduler_ops_v1 = {
    .abi_version = AGE_SCHEDULER_INTERFACE_VERSION,
    .struct_size = sizeof(struct age_scheduler_ops_v1),
    .async_submit = age_xox_runtime_async_submit,
    .async_submit_priority = age_xox_runtime_async_submit_priority,
    .async_take = age_xox_runtime_async_take,
};

static const struct age_process_ops_v1 age_xox_process_ops_v1 = {
    .abi_version = AGE_PROCESS_INTERFACE_VERSION,
    .struct_size = sizeof(struct age_process_ops_v1),
    .process_self = age_xox_runtime_process_self,
    .process_info = age_xox_runtime_process_info,
    .thread_create = age_xox_runtime_thread_create,
    .thread_info = age_xox_runtime_thread_info,
    .thread_yield = age_xox_runtime_thread_yield,
    .thread_sleep = age_xox_runtime_thread_sleep,
    .thread_park = age_xox_runtime_thread_park,
    .thread_unpark = age_xox_runtime_thread_unpark,
    .thread_exit = age_xox_runtime_thread_exit,
    .handle_close = age_xox_runtime_process_handle_close,
};

static age_status_t age_xox_runtime_query_interface(
    void *context,
    const struct age_uuid *interface_uuid,
    uint32_t minimum_version,
    const void **interface_out)
{
    const struct age_uuid memory_uuid = AGE_MEMORY_INTERFACE_UUID_INIT;
    const struct age_uuid scheduler_uuid =
        AGE_SCHEDULER_INTERFACE_UUID_INIT;
    const struct age_uuid process_uuid =
        AGE_PROCESS_INTERFACE_UUID_INIT;
    struct age_xox_loader_slot *slot = context;
    uint32_t current_version;
    const void *interface;

    if (!slot || !slot->loader || !interface_uuid || !interface_out ||
        !age_version_major(minimum_version))
        return AGE_EINVAL;
    *interface_out = NULL;
    if (age_uuid_equal(interface_uuid, &memory_uuid)) {
        current_version = AGE_MEMORY_INTERFACE_VERSION;
        interface = &age_xox_memory_ops_v1;
    } else if (age_uuid_equal(interface_uuid, &scheduler_uuid)) {
        current_version = AGE_SCHEDULER_INTERFACE_VERSION;
        interface = &age_xox_scheduler_ops_v1;
    } else if (age_uuid_equal(interface_uuid, &process_uuid)) {
        current_version = AGE_PROCESS_INTERFACE_VERSION;
        interface = &age_xox_process_ops_v1;
    } else {
        return AGE_ENOENT;
    }
    if (age_version_major(minimum_version) !=
            age_version_major(current_version) ||
        minimum_version > current_version)
        return AGE_EVERSION;
    *interface_out = interface;
    return AGE_OK;
}

static age_status_t age_xox_invoke(
    struct age_xox_loader *loader,
    struct age_xox_loader_slot *slot,
    uint32_t event)
{
    return loader->executor.invoke(loader->executor.context, &slot->mapping,
                                   &slot->runtime, slot->module_id, event,
                                   NULL, 0);
}

age_status_t age_xox_loader_tick(struct age_xox_loader *loader)
{
    uint32_t index;

    if (!loader)
        return AGE_EINVAL;
    for (index = 0; index < loader->max_modules; ++index) {
        struct age_xox_loader_slot *slot = &loader->slots[index];

        if (!slot->in_use || slot->state != AGE_XOX_SLOT_ACTIVE)
            continue;
        /* A failing tick is reported through the module's watchdog: the
         * executor already quarantines on exception or deadline overrun. */
        (void)age_xox_invoke(loader, slot, AGE_XOX_TICK);
    }
    return AGE_OK;
}

static age_status_t age_xox_install_declared_patch(
    struct age_xox_loader *loader,
    struct age_xox_loader_slot *slot,
    const struct age_xox_image_view *image)
{
    struct age_patch_manifest manifest;
    struct age_patch_transaction transaction;
    uint32_t index;
    age_status_t status;

    if (!image->header->patch_count)
        return AGE_OK;
    if (!loader->executor.resolve_patch)
        return AGE_ENOTSUP;
    age_memset(&manifest, 0, sizeof(manifest));
    manifest.abi_version = AGE_XOX_ABI_VERSION;
    manifest.struct_size = sizeof(manifest);
    manifest.identity = image->manifest->identity;
    age_memcpy(manifest.name, image->manifest->name,
                 sizeof(manifest.name));
    if (image->header->flags & AGE_XOX_IMAGE_RECOVERY)
        manifest.flags = AGE_PATCH_RECOVERY;
    status = age_xox_runtime_patch_begin(slot, slot->module_id, &manifest,
                                           &transaction);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < image->header->patch_count; ++index) {
        const struct age_xox_patch_record *record = &image->patches[index];
        struct age_patch_operation operation;

        age_memset(&operation, 0, sizeof(operation));
        operation.service_uuid = record->service_uuid;
        operation.interface_major = record->interface_major;
        operation.method_id = record->method_id;
        operation.mode = record->mode;
        operation.priority = record->priority;
        status = loader->executor.resolve_patch(
            loader->executor.context, &slot->mapping,
            record->function_offset, record->context_offset,
            &operation.implementation, &operation.implementation_context);
        if (status != AGE_OK)
            goto abort;
        status = age_patch_stage(&transaction, &operation);
        if (status != AGE_OK)
            goto abort;
    }
    status = age_xox_loader_patch_commit(loader, &transaction);
    if (status != AGE_OK)
        goto abort;
    return AGE_OK;
abort:
    age_patch_abort(&transaction);
    return status;
}

static age_status_t age_xox_cleanup_resources(
    struct age_xox_loader *loader,
    struct age_xox_loader_slot *slot)
{
    age_status_t first_error = AGE_OK;
    uint32_t index;

    for (index = loader->patches_per_module; index > 0; --index) {
        struct age_xox_tracked_patch *record = &slot->patches[index - 1];
        age_status_t status;

        if (!record->in_use)
            continue;
        status = age_patch_remove(loader->core, record->patch_id);
        if (status == AGE_OK || status == AGE_ENOENT) {
            age_memset(record, 0, sizeof(*record));
        } else if (first_error == AGE_OK) {
            first_error = status;
        }
    }
    for (index = loader->services_per_module; index > 0; --index) {
        struct age_xox_tracked_service *record = &slot->services[index - 1];
        age_status_t status;

        if (!record->in_use)
            continue;
        status = age_service_unpublish(loader->core, slot->module_id,
                                         &record->uuid,
                                         record->interface_major);
        if (status == AGE_OK || status == AGE_ENOENT) {
            age_memset(record, 0, sizeof(*record));
        } else if (first_error == AGE_OK) {
            first_error = status;
        }
    }
    {
        age_status_t status = age_process_release_owner(
            loader->core, slot->module_id);

        if (status != AGE_OK && first_error == AGE_OK)
            first_error = status;
    }
    return first_error;
}

static void age_xox_patch_tracking_clear(
    struct age_xox_loader *loader,
    struct age_xox_loader_slot *slot)
{
    age_memset(slot->patches, 0,
                 loader->patches_per_module * sizeof(*slot->patches));
}

static age_status_t age_xox_update_restore_services(
    struct age_xox_loader *loader,
    struct age_xox_update_context *update)
{
    uint32_t index = update->service_snapshot_count;

    while (index > 0U) {
        struct age_service_snapshot *snapshot =
            &update->service_snapshots[--index];
        struct age_xox_tracked_service *record;
        age_status_t status = age_service_restore(
            loader->core, update->candidate_slot->module_id, snapshot);

        if (status != AGE_OK)
            return status;
        record = age_xox_service_record(
            loader, update->candidate_slot, &snapshot->descriptor.uuid,
            age_version_major(snapshot->descriptor.interface_version),
            false);
        if (record)
            age_memset(record, 0, sizeof(*record));
    }
    return AGE_OK;
}

static bool age_xox_update_covers_old_services(
    struct age_xox_loader *loader,
    struct age_xox_update_context *update)
{
    uint32_t index;

    for (index = 0; index < loader->services_per_module; ++index) {
        const struct age_xox_tracked_service *record =
            &update->old_slot->services[index];
        struct age_service_snapshot *snapshot;

        if (!record->in_use)
            continue;
        snapshot = age_xox_update_snapshot_find(
            update, &record->uuid, record->interface_major);
        if (!snapshot || !snapshot->existed ||
            snapshot->provider_module != update->old_slot->module_id)
            return false;
    }
    return true;
}

static void age_xox_update_commit_service_tracking(
    struct age_xox_loader *loader,
    struct age_xox_update_context *update)
{
    uint32_t index;

    for (index = 0; index < loader->services_per_module; ++index) {
        struct age_xox_tracked_service *record =
            &update->old_slot->services[index];

        if (record->in_use && age_xox_update_snapshot_find(
                                  update, &record->uuid,
                                  record->interface_major))
            age_memset(record, 0, sizeof(*record));
    }
}

static age_status_t age_xox_update_capture_patch_ledger(
    struct age_xox_loader *loader,
    struct age_xox_update_context *update)
{
    age_status_t status = age_lock(loader->core,
                                       &loader->core->management_lock);

    if (status != AGE_OK)
        return status;
    age_memcpy(&update->ledger_before, &loader->core->ledger,
                 sizeof(update->ledger_before));
    age_unlock(&loader->core->management_lock);
    return AGE_OK;
}

static age_status_t age_xox_update_restore_patch_ledger(
    struct age_xox_loader *loader,
    const struct age_xox_update_context *update)
{
    struct age_boot_ledger *ledger = &loader->core->ledger;
    age_status_t status = age_lock(loader->core,
                                       &loader->core->management_lock);

    if (status != AGE_OK)
        return status;
    ledger->boot_stable = update->ledger_before.boot_stable;
    ledger->active_patch_count =
        update->ledger_before.active_patch_count;
    ledger->last_patch_valid = update->ledger_before.last_patch_valid;
    ledger->last_patch = update->ledger_before.last_patch;
    age_memcpy(ledger->active_patches,
                 update->ledger_before.active_patches,
                 sizeof(ledger->active_patches));
    status = age_ledger_save(loader->core);
    age_unlock(&loader->core->management_lock);
    return status;
}

static age_status_t age_xox_update_discard_candidate(
    struct age_xox_loader *loader,
    struct age_xox_update_context *update)
{
    struct age_xox_loader_slot *slot = update->candidate_slot;
    age_status_t status;

    if (!slot || !slot->in_use)
        return AGE_OK;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    slot->state = AGE_XOX_SLOT_UNLOADING;
    age_xox_loader_unlock(loader);
    {
        bool lifecycle_failed = false;

        if (age_xox_invoke(loader, slot, AGE_XOX_QUIESCE) != AGE_OK)
            lifecycle_failed = true;
        if (age_xox_invoke(loader, slot, AGE_XOX_STOP) != AGE_OK)
            lifecycle_failed = true;
        if (age_xox_invoke(loader, slot, AGE_XOX_FINI) != AGE_OK)
            lifecycle_failed = true;
        if (lifecycle_failed)
            age_log_message(
                loader->core, 4U,
                "update: candidate lifecycle cleanup failed");
    }
    status = age_patch_remove_module_atomic(loader->core,
                                               slot->module_id);
    if (status != AGE_OK)
        return status;
    age_xox_patch_tracking_clear(loader, slot);
    status = age_xox_update_restore_services(loader, update);
    if (status != AGE_OK)
        return status;
    slot->update = NULL;
    return age_xox_finish_unload(loader, slot, false);
}

static age_status_t age_xox_update_resume_old(
    struct age_xox_loader *loader,
    struct age_xox_update_context *update)
{
    age_status_t status;

    if (!update->old_quiesced)
        return AGE_OK;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    if (!update->old_slot->in_use ||
        update->old_slot->state != AGE_XOX_SLOT_UPDATING) {
        age_xox_loader_unlock(loader);
        return AGE_ESTATE;
    }
    update->old_slot->state = AGE_XOX_SLOT_ACTIVE;
    age_xox_loader_unlock(loader);
    update->old_quiesced = false;
    return age_xox_invoke(loader, update->old_slot, AGE_XOX_START);
}

static void age_xox_update_release(
    struct age_xox_loader *loader,
    struct age_xox_update_context *update)
{
    size_t method_count;
    size_t method_bytes;
    size_t snapshot_bytes;

    if (!update)
        return;
    method_count = (size_t)update->service_snapshot_capacity *
                   loader->core->config.max_methods_per_service;
    method_bytes = method_count * sizeof(*update->snapshot_methods);
    snapshot_bytes = (size_t)update->service_snapshot_capacity *
                     sizeof(*update->service_snapshots);
    if (update->state) {
        age_memset(update->state, 0, update->state_capacity);
        loader->core->host.free(loader->core->host.context, update->state,
                                update->state_capacity);
    }
    if (update->snapshot_methods) {
        age_memset(update->snapshot_methods, 0, method_bytes);
        loader->core->host.free(loader->core->host.context,
                                update->snapshot_methods, method_bytes);
    }
    if (update->service_snapshots) {
        age_memset(update->service_snapshots, 0, snapshot_bytes);
        loader->core->host.free(loader->core->host.context,
                                update->service_snapshots, snapshot_bytes);
    }
    age_memset(update, 0, sizeof(*update));
}

static age_status_t age_xox_finish_unload(
    struct age_xox_loader *loader,
    struct age_xox_loader_slot *slot,
    bool invoke_lifecycle)
{
    age_status_t first_error = AGE_OK;
    age_status_t status;

    if (invoke_lifecycle) {
        status = age_xox_invoke(loader, slot, AGE_XOX_QUIESCE);
        if (status != AGE_OK && first_error == AGE_OK)
            first_error = status;
        status = age_xox_invoke(loader, slot, AGE_XOX_STOP);
        if (status != AGE_OK && first_error == AGE_OK)
            first_error = status;
        status = age_xox_invoke(loader, slot, AGE_XOX_FINI);
        if (status != AGE_OK && first_error == AGE_OK)
            first_error = status;
    }
    status = age_async_cancel_module(loader->core, slot->module_id);
    if (status != AGE_OK && first_error == AGE_OK)
        first_error = status;
    if (status != AGE_OK)
        return first_error;
    status = age_xox_cleanup_resources(loader, slot);
    if (status != AGE_OK && first_error == AGE_OK)
        first_error = status;
    if (status != AGE_OK)
        return first_error;
    if (loader->executor.module_memory_release) {
        status = loader->executor.module_memory_release(
            loader->executor.context, slot->module_id);
        if (status != AGE_OK) {
            if (first_error == AGE_OK)
                first_error = status;
            return first_error;
        }
    }
    status = age_module_watchdog_configure(loader->core, slot->module_id, 0);
    if (status != AGE_OK && status != AGE_ENOENT &&
        first_error == AGE_OK)
        first_error = status;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    status = age_module_unregister(loader->core, slot->module_id);
    if (status != AGE_OK) {
        age_xox_loader_unlock(loader);
        if (first_error == AGE_OK)
            first_error = status;
        return first_error;
    }
    if (loader->core->host.api_release_owner)
        loader->core->host.api_release_owner(loader->core->host.context,
                                             slot->module_id);
    loader->executor.unmap(loader->executor.context, &slot->mapping);
    age_xox_slot_release(slot);
    age_xox_loader_unlock(loader);
    return first_error;
}

void age_xox_loader_default_config(
    struct age_xox_loader_config *config)
{
    if (!config)
        return;
    age_memset(config, 0, sizeof(*config));
    config->struct_size = sizeof(*config);
    config->max_update_state_size = AGE_XOX_DEFAULT_UPDATE_STATE_SIZE;
}

age_status_t age_xox_loader_create(
    struct age_core *core,
    const struct age_xox_loader_config *config,
    struct age_xox_loader **loader_out)
{
    struct age_xox_loader *loader;
    uint32_t max_modules;
    size_t slot_bytes;
    size_t service_count;
    size_t service_bytes;
    size_t patch_count;
    size_t patch_bytes;
    uint32_t index;

    if (!core || !config || !loader_out ||
        config->struct_size < sizeof(*config) ||
        config->executor.struct_size < sizeof(config->executor) ||
        age_version_major(config->executor.abi_version) != AGE_ABI_MAJOR ||
        !config->executor.map || !config->executor.link ||
        !config->executor.unmap ||
        !config->executor.invoke ||
        (!!config->executor.module_memory_alloc !=
         !!config->executor.module_memory_free) ||
        (!!config->executor.module_memory_alloc !=
         !!config->executor.module_memory_release))
        return AGE_EINVAL;
    max_modules = config->max_modules ? config->max_modules
                                      : core->config.max_modules - 1;
    if (!max_modules || max_modules >= core->config.max_modules)
        return AGE_EINVAL;
    if (!age_xox_size_multiply(max_modules, sizeof(*loader->slots),
                                 &slot_bytes) ||
        !age_xox_size_multiply(max_modules, core->config.max_services,
                                 &service_count) ||
        !age_xox_size_multiply(service_count, sizeof(*loader->services),
                                 &service_bytes) ||
        !age_xox_size_multiply(max_modules, core->config.max_active_patches,
                                 &patch_count) ||
        !age_xox_size_multiply(patch_count, sizeof(*loader->patches),
                                 &patch_bytes))
        return AGE_EINVAL;
    loader = core->host.alloc(core->host.context, sizeof(*loader),
                              sizeof(void *));
    if (!loader)
        return AGE_ENOMEM;
    age_memset(loader, 0, sizeof(*loader));
    loader->core = core;
    loader->max_modules = max_modules;
    loader->services_per_module = core->config.max_services;
    loader->patches_per_module = core->config.max_active_patches;
    loader->max_update_state_size = config->max_update_state_size
        ? config->max_update_state_size
        : AGE_XOX_DEFAULT_UPDATE_STATE_SIZE;
    loader->executor = config->executor;
    loader->slots = core->host.alloc(core->host.context, slot_bytes,
                                     sizeof(void *));
    loader->services = core->host.alloc(core->host.context, service_bytes,
                                        sizeof(void *));
    loader->patches = core->host.alloc(core->host.context, patch_bytes,
                                       sizeof(void *));
    if (!loader->slots || !loader->services || !loader->patches)
        goto allocation_failed;
    age_memset(loader->slots, 0, slot_bytes);
    age_memset(loader->services, 0, service_bytes);
    age_memset(loader->patches, 0, patch_bytes);
    for (index = 0; index < max_modules; ++index) {
        struct age_xox_runtime *runtime = &loader->slots[index].runtime;

        loader->slots[index].loader = loader;
        loader->slots[index].services = &loader->services[
            (size_t)index * loader->services_per_module];
        loader->slots[index].patches = &loader->patches[
            (size_t)index * loader->patches_per_module];
        runtime->abi_version = AGE_XOX_ABI_VERSION;
        runtime->struct_size = sizeof(*runtime);
        runtime->context = &loader->slots[index];
        runtime->service_publish = age_xox_runtime_service_publish;
        runtime->service_acquire = age_xox_runtime_service_acquire;
        runtime->service_unpublish = age_xox_runtime_service_unpublish;
        runtime->service_call = age_xox_runtime_service_call;
        runtime->async_submit = age_xox_runtime_async_submit;
        runtime->async_take = age_xox_runtime_async_take;
        runtime->patch_begin = age_xox_runtime_patch_begin;
        runtime->patch_stage = age_xox_runtime_patch_stage;
        runtime->patch_commit = age_xox_runtime_patch_commit_dispatch;
        runtime->patch_remove = age_xox_runtime_patch_remove;
        runtime->heartbeat = age_xox_runtime_heartbeat;
        runtime->memory_alloc = age_xox_runtime_memory_alloc;
        runtime->memory_free = age_xox_runtime_memory_free;
        runtime->panic = age_xox_runtime_panic;
        runtime->agent_resolve = age_xox_runtime_agent_resolve;
        runtime->phys_read = age_xox_runtime_phys_read;
        runtime->phys_write = age_xox_runtime_phys_write;
        runtime->translate = age_xox_runtime_translate;
        runtime->kernel_profile_install =
            age_xox_runtime_kernel_profile_install;
        runtime->process_root = age_xox_runtime_process_root;
        runtime->snapshot_begin = age_xox_runtime_snapshot_begin;
        runtime->snapshot_end = age_xox_runtime_snapshot_end;
        runtime->task_open = age_xox_runtime_task_open;
        runtime->task_read = age_xox_runtime_task_read;
        runtime->task_write = age_xox_runtime_task_write;
        runtime->memory_regions = age_xox_runtime_memory_regions;
        runtime->module_find = age_xox_runtime_module_find;
        runtime->module_iterate = age_xox_runtime_module_iterate;
        runtime->vaddr_to_paddr = age_xox_runtime_vaddr_to_paddr;
        runtime->memory_watch = age_xox_runtime_memory_watch;
        runtime->event_subscribe = age_xox_runtime_event_subscribe;
        runtime->event_poll = age_xox_runtime_event_poll;
        runtime->handle_close = age_xox_runtime_handle_close;
        runtime->async_submit_priority =
            age_xox_runtime_async_submit_priority;
        runtime->query_interface = age_xox_runtime_query_interface;
    }
    *loader_out = loader;
    return AGE_OK;

allocation_failed:
    if (loader->patches)
        core->host.free(core->host.context, loader->patches, patch_bytes);
    if (loader->services)
        core->host.free(core->host.context, loader->services, service_bytes);
    if (loader->slots)
        core->host.free(core->host.context, loader->slots, slot_bytes);
    core->host.free(core->host.context, loader, sizeof(*loader));
    return AGE_ENOMEM;
}

age_status_t age_xox_loader_destroy(struct age_xox_loader *loader)
{
    struct age_core *core;
    size_t slot_bytes;
    size_t service_bytes;
    size_t patch_bytes;
    uint32_t index;

    if (!loader)
        return AGE_EINVAL;
    for (index = 0; index < loader->max_modules; ++index) {
        age_module_id_t module_id;
        age_status_t status;

        status = age_xox_loader_lock(loader);
        if (status != AGE_OK)
            return status;
        module_id = loader->slots[index].in_use
                        ? loader->slots[index].module_id
                        : 0;
        age_xox_loader_unlock(loader);
        if (!module_id)
            continue;
        status = age_xox_loader_unload(loader, module_id);
        if (status != AGE_OK) {
            bool still_loaded;
            age_status_t unload_status = status;

            status = age_xox_loader_lock(loader);
            if (status != AGE_OK)
                return status;
            still_loaded = age_xox_slot_find(loader, module_id) != NULL;
            age_xox_loader_unlock(loader);
            if (still_loaded)
                return unload_status;
        }
    }
    core = loader->core;
    slot_bytes = (size_t)loader->max_modules * sizeof(*loader->slots);
    service_bytes = (size_t)loader->max_modules *
                    loader->services_per_module * sizeof(*loader->services);
    patch_bytes = (size_t)loader->max_modules *
                  loader->patches_per_module * sizeof(*loader->patches);
    core->host.free(core->host.context, loader->patches, patch_bytes);
    core->host.free(core->host.context, loader->services, service_bytes);
    core->host.free(core->host.context, loader->slots, slot_bytes);
    core->host.free(core->host.context, loader, sizeof(*loader));
    return AGE_OK;
}

static age_status_t age_xox_loader_load_internal(
    struct age_xox_loader *loader,
    const void *blob,
    size_t blob_size,
    age_module_id_t *module_id_out,
    struct age_xox_update_context *update)
{
    struct age_xox_image_view image;
    struct age_module_descriptor descriptor;
    struct age_xox_loader_slot *slot;
    age_status_t status;
    bool mapped = false;
    bool registered = false;
    bool init_invoked = false;
    bool started = false;

    if (!loader || !blob || !module_id_out)
        return AGE_EINVAL;
    *module_id_out = 0;
    status = age_xox_image_authenticate(loader->core, blob, blob_size,
                                          &image);
    if (status != AGE_OK)
        return status;
    if ((image.header->flags & AGE_XOX_IMAGE_SERVICE_PROVIDER) &&
        !(image.manifest->capabilities & AGE_CAP_PUBLISH_SERVICE))
        return AGE_EPERM;
    if (image.header->patch_count &&
        !(image.manifest->capabilities & AGE_CAP_PATCH_MODULE))
        return AGE_EPERM;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    if ((update && loader->active_update != update) ||
        (!update && loader->active_update)) {
        age_xox_loader_unlock(loader);
        return AGE_EBUSY;
    }
    slot = age_xox_slot_reserve(loader, update);
    age_xox_loader_unlock(loader);
    if (!slot)
        return AGE_ENOSPC;
    slot->runtime.abi_version = image.header->required_abi_version;
    status = loader->executor.map(loader->executor.context, &image,
                                  &slot->mapping);
    if (status != AGE_OK)
        goto fail;
    mapped = true;
    age_memset(&descriptor, 0, sizeof(descriptor));
    descriptor.abi_version = AGE_XOX_ABI_VERSION;
    descriptor.struct_size = sizeof(descriptor);
    descriptor.identity = image.manifest->identity;
    descriptor.capabilities = image.manifest->capabilities;
    age_memcpy(descriptor.name, image.manifest->name,
                 sizeof(descriptor.name));
    status = age_module_register(loader->core, &descriptor,
                                   &slot->module_id);
    if (status != AGE_OK)
        goto fail;
    registered = true;
    slot->identity = descriptor.identity;
    age_memcpy(slot->name, descriptor.name, sizeof(slot->name));
    slot->capabilities = descriptor.capabilities;
    slot->watchdog_timeout_ns = image.manifest->watchdog_timeout_ns;
    slot->manifest_flags = image.manifest->flags;
    *module_id_out = slot->module_id;
    status = age_module_watchdog_configure(
        loader->core, slot->module_id,
        image.manifest->watchdog_timeout_ns);
    if (status != AGE_OK)
        goto fail;
    status = loader->executor.link(loader->executor.context, &slot->mapping,
                                   &image, &slot->runtime,
                                   slot->module_id);
    if (status != AGE_OK)
        goto fail;
    status = age_xox_invoke(loader, slot, AGE_XOX_PROBE);
    if (status != AGE_OK)
        goto fail;
    init_invoked = true;
    status = age_xox_invoke(loader, slot, AGE_XOX_INIT);
    if (status != AGE_OK)
        goto fail;
    if (slot->update && slot->update->state) {
        struct age_xox_update_import import;

        age_memset(&import, 0, sizeof(import));
        import.source_identity = slot->update->old_slot->identity;
        import.state = slot->update->state;
        import.size = slot->update->state_size;
        status = loader->executor.invoke(
            loader->executor.context, &slot->mapping, &slot->runtime,
            slot->module_id, AGE_XOX_UPDATE_IMPORT, &import,
            sizeof(import));
        if (status != AGE_OK)
            goto fail;
    }
    status = age_xox_install_declared_patch(loader, slot, &image);
    if (status != AGE_OK)
        goto fail;
    status = age_xox_invoke(loader, slot, AGE_XOX_START);
    if (status != AGE_OK)
        goto fail;
    started = true;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        goto fail;
    slot->state = AGE_XOX_SLOT_ACTIVE;
    age_xox_loader_unlock(loader);
    return AGE_OK;

fail:
    if (registered) {
        age_status_t cleanup_status;

        cleanup_status = age_xox_loader_lock(loader);
        if (cleanup_status != AGE_OK)
            return cleanup_status;
        slot->state = AGE_XOX_SLOT_UNLOADING;
        age_xox_loader_unlock(loader);
        if (started) {
            (void)age_xox_invoke(loader, slot, AGE_XOX_QUIESCE);
            (void)age_xox_invoke(loader, slot, AGE_XOX_STOP);
        }
        if (init_invoked)
            (void)age_xox_invoke(loader, slot, AGE_XOX_FINI);
        if (slot->update) {
            cleanup_status = age_patch_remove_module_atomic(
                loader->core, slot->module_id);
            if (cleanup_status == AGE_OK) {
                age_xox_patch_tracking_clear(loader, slot);
                cleanup_status = age_xox_update_restore_services(
                    loader, slot->update);
            }
            if (cleanup_status == AGE_OK)
                cleanup_status = age_xox_cleanup_resources(loader, slot);
        } else {
            cleanup_status = age_xox_cleanup_resources(loader, slot);
        }
        if (cleanup_status == AGE_OK &&
            loader->executor.module_memory_release) {
            cleanup_status = loader->executor.module_memory_release(
                loader->executor.context, slot->module_id);
        }
        if (cleanup_status != AGE_OK)
            return cleanup_status;
    }
    {
        age_status_t release_status = age_xox_loader_lock(loader);

        if (release_status != AGE_OK)
            return release_status;
        if (registered) {
            release_status = age_module_unregister(loader->core,
                                                     slot->module_id);
            if (release_status != AGE_OK) {
                age_xox_loader_unlock(loader);
                return release_status;
            }
        }
        if (mapped)
            loader->executor.unmap(loader->executor.context, &slot->mapping);
    }
    age_xox_slot_release(slot);
    age_xox_loader_unlock(loader);
    *module_id_out = 0;
    return status;
}

age_status_t age_xox_loader_load(
    struct age_xox_loader *loader,
    const void *blob,
    size_t blob_size,
    age_module_id_t *module_id_out)
{
    void *snapshot = NULL;
    age_status_t status;

    if (!loader || !blob || !module_id_out)
        return AGE_EINVAL;
    *module_id_out = 0;
    status = age_xox_blob_snapshot(loader, blob, blob_size, &snapshot);
    if (status != AGE_OK)
        return status;
    status = age_xox_loader_load_internal(loader, snapshot, blob_size,
                                            module_id_out, NULL);
    age_xox_blob_snapshot_release(loader, snapshot, blob_size);
    return status;
}

age_status_t age_xox_loader_unload(
    struct age_xox_loader *loader,
    age_module_id_t module_id)
{
    struct age_xox_loader_slot *slot;
    bool invoke_lifecycle;
    age_status_t status;

    if (!loader || !module_id)
        return AGE_EINVAL;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    slot = age_xox_slot_find(loader, module_id);
    if (!slot) {
        age_xox_loader_unlock(loader);
        return AGE_ENOENT;
    }
    invoke_lifecycle = slot->state == AGE_XOX_SLOT_ACTIVE;
    if (loader->active_update || slot->update ||
        slot->state == AGE_XOX_SLOT_LOADING ||
        slot->state == AGE_XOX_SLOT_UPDATING) {
        age_xox_loader_unlock(loader);
        return AGE_EBUSY;
    }
    slot->state = AGE_XOX_SLOT_UNLOADING;
    age_xox_loader_unlock(loader);
    return age_xox_finish_unload(loader, slot, invoke_lifecycle);
}

age_status_t age_xox_loader_update(
    struct age_xox_loader *loader,
    age_module_id_t module_id,
    const void *blob,
    size_t blob_size,
    age_module_id_t *new_module_id_out)
{
    struct age_xox_update_context update;
    struct age_xox_update_export export;
    struct age_xox_image_view image;
    struct age_fault_report fault;
    void *blob_snapshot = NULL;
    size_t method_count;
    size_t method_bytes;
    size_t snapshot_bytes;
    uint32_t module_state;
    age_module_id_t candidate_id = 0;
    bool committed = false;
    bool stateful;
    bool transaction_reserved = false;
    age_status_t original_status;
    age_status_t status;

    if (!loader || !module_id || !blob || !blob_size ||
        !new_module_id_out)
        return AGE_EINVAL;
    *new_module_id_out = 0;
    age_memset(&update, 0, sizeof(update));
    status = age_xox_blob_snapshot(loader, blob, blob_size,
                                     &blob_snapshot);
    if (status != AGE_OK)
        return status;
    status = age_xox_image_authenticate(loader->core, blob_snapshot,
                                          blob_size,
                                          &image);
    if (status != AGE_OK)
        goto out_release;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        goto out_release;
    if (loader->active_update) {
        age_xox_loader_unlock(loader);
        status = AGE_EBUSY;
        goto out_release;
    }
    update.old_slot = age_xox_slot_find(loader, module_id);
    if (!update.old_slot ||
        update.old_slot->state != AGE_XOX_SLOT_ACTIVE) {
        age_xox_loader_unlock(loader);
        status = AGE_ENOENT;
        goto out_release;
    }
    if (!age_uuid_equal(&update.old_slot->identity.uuid,
                          &image.manifest->identity.uuid) ||
        age_identity_equal(&update.old_slot->identity,
                             &image.manifest->identity)) {
        age_xox_loader_unlock(loader);
        status = AGE_EVERSION;
        goto out_release;
    }
    stateful = !!(update.old_slot->manifest_flags &
                  AGE_XOX_MANIFEST_STATEFUL_UPDATE);
    if (stateful != !!(image.manifest->flags &
                       AGE_XOX_MANIFEST_STATEFUL_UPDATE)) {
        age_xox_loader_unlock(loader);
        status = AGE_EVERSION;
        goto out_release;
    }
    loader->active_update = &update;
    update.old_slot->state = AGE_XOX_SLOT_UPDATING;
    transaction_reserved = true;
    age_xox_loader_unlock(loader);
    status = age_module_get_state(loader->core, module_id, &module_state);
    if (status != AGE_OK)
        goto out_release;
    if (module_state != AGE_MODULE_ACTIVE) {
        status = AGE_ESTATE;
        goto out_release;
    }
    update.service_snapshot_capacity = loader->services_per_module;
    if (!age_xox_size_multiply(
            update.service_snapshot_capacity,
            sizeof(*update.service_snapshots), &snapshot_bytes) ||
        !age_xox_size_multiply(
            update.service_snapshot_capacity,
            loader->core->config.max_methods_per_service, &method_count) ||
        !age_xox_size_multiply(method_count,
                                 sizeof(*update.snapshot_methods),
                                 &method_bytes))
        goto invalid_release;
    update.service_snapshots = loader->core->host.alloc(
        loader->core->host.context, snapshot_bytes, sizeof(void *));
    update.snapshot_methods = loader->core->host.alloc(
        loader->core->host.context, method_bytes, sizeof(void *));
    if (!update.service_snapshots || !update.snapshot_methods) {
        status = AGE_ENOMEM;
        goto out_release;
    }
    age_memset(update.service_snapshots, 0, snapshot_bytes);
    age_memset(update.snapshot_methods, 0, method_bytes);
    if (stateful) {
        update.state_capacity = loader->max_update_state_size;
        update.state = loader->core->host.alloc(
            loader->core->host.context, update.state_capacity,
            sizeof(void *));
        if (!update.state) {
            status = AGE_ENOMEM;
            goto out_release;
        }
        age_memset(update.state, 0, update.state_capacity);
    }
    status = age_xox_update_capture_patch_ledger(loader, &update);
    if (status != AGE_OK)
        goto out_release;
    status = age_async_cancel_module(loader->core, module_id);
    if (status != AGE_OK)
        goto out_release;
    update.old_quiesced = true;
    status = age_xox_invoke(loader, update.old_slot, AGE_XOX_QUIESCE);
    if (status != AGE_OK)
        goto rollback_without_candidate;
    if (stateful) {
        age_memset(&export, 0, sizeof(export));
        export.target_identity = image.manifest->identity;
        export.state = update.state;
        export.capacity = update.state_capacity;
        export.size_out = &update.state_size;
        status = loader->executor.invoke(
            loader->executor.context, &update.old_slot->mapping,
            &update.old_slot->runtime, update.old_slot->module_id,
            AGE_XOX_UPDATE_EXPORT, &export, sizeof(export));
        if (status != AGE_OK)
            goto rollback_without_candidate;
        if (update.state_size > update.state_capacity) {
            status = AGE_ECORRUPT;
            goto rollback_without_candidate;
        }
    }
    age_log_message(loader->core, 2U,
                      "update: candidate transaction started");
    status = age_xox_loader_load_internal(
        loader, blob_snapshot, blob_size, &candidate_id, &update);
    if (status != AGE_OK) {
        original_status = status;
        if (update.candidate_slot && update.candidate_slot->in_use)
            goto rollback_panic;
        status = age_xox_update_restore_patch_ledger(loader, &update);
        if (status != AGE_OK)
            goto rollback_panic;
        status = age_xox_update_resume_old(loader, &update);
        if (status != AGE_OK)
            goto rollback_panic;
        age_log_message(loader->core, 3U,
                          "update: candidate rejected; old module resumed");
        status = original_status;
        goto out_release;
    }
    if (!update.candidate_slot ||
        update.candidate_slot->module_id != candidate_id ||
        !age_xox_update_covers_old_services(loader, &update)) {
        status = AGE_EVERSION;
        goto rollback_candidate;
    }
    status = age_patch_remove_module_atomic(loader->core, module_id);
    if (status != AGE_OK)
        goto rollback_candidate;

    age_xox_patch_tracking_clear(loader, update.old_slot);
    age_xox_update_commit_service_tracking(loader, &update);
    update.candidate_slot->update = NULL;
    committed = true;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        goto committed_retirement_failure;
    update.old_slot->state = AGE_XOX_SLOT_UNLOADING;
    age_xox_loader_unlock(loader);
    {
        bool lifecycle_failed = false;

        if (age_xox_invoke(loader, update.old_slot, AGE_XOX_STOP) !=
            AGE_OK)
            lifecycle_failed = true;
        if (age_xox_invoke(loader, update.old_slot, AGE_XOX_FINI) !=
            AGE_OK)
            lifecycle_failed = true;
        if (lifecycle_failed)
            age_log_message(loader->core, 4U,
                              "update: retired module lifecycle failed");
    }
    status = age_xox_finish_unload(loader, update.old_slot, false);
    if (status != AGE_OK)
        goto committed_retirement_failure;
    *new_module_id_out = candidate_id;
    age_log_message(loader->core, 2U,
                      "update: candidate committed");
    status = AGE_OK;
    goto out_release;

rollback_candidate:
    original_status = status;
    status = age_xox_update_discard_candidate(loader, &update);
    if (status != AGE_OK)
        goto rollback_panic;
    status = age_xox_update_restore_patch_ledger(loader, &update);
    if (status != AGE_OK)
        goto rollback_panic;
    goto resume_old;
rollback_without_candidate:
    original_status = status;
resume_old:
    status = age_xox_update_resume_old(loader, &update);
    if (status != AGE_OK)
        goto rollback_panic;
    age_log_message(loader->core, 3U,
                      "update: transaction rolled back");
    status = original_status;
    goto out_release;

committed_retirement_failure:
    age_log_message(loader->core, 4U,
                      "update: committed with retired image retained");
    *new_module_id_out = candidate_id;
    status = AGE_OK;
    goto out_release;

rollback_panic:
    age_memset(&fault, 0, sizeof(fault));
    fault.reason = AGE_FAULT_CORE_INVARIANT;
    fault.suspected_module = candidate_id ? candidate_id : module_id;
    age_core_panic(loader->core, &fault);
    status = AGE_EPANIC;
    goto out_release;
invalid_release:
    status = AGE_EINVAL;
out_release:
    if (transaction_reserved) {
        age_status_t lock_status = age_xox_loader_lock(loader);

        if (lock_status != AGE_OK) {
            age_memset(&fault, 0, sizeof(fault));
            fault.reason = AGE_FAULT_CORE_INVARIANT;
            fault.suspected_module = candidate_id ? candidate_id : module_id;
            age_core_panic(loader->core, &fault);
            return AGE_EPANIC;
        }
        if (loader->active_update != &update) {
            age_xox_loader_unlock(loader);
            age_memset(&fault, 0, sizeof(fault));
            fault.reason = AGE_FAULT_CORE_INVARIANT;
            fault.suspected_module = candidate_id ? candidate_id : module_id;
            age_core_panic(loader->core, &fault);
            return AGE_EPANIC;
        }
        loader->active_update = NULL;
        if (update.old_slot->in_use &&
            update.old_slot->state == AGE_XOX_SLOT_UPDATING) {
            update.old_slot->state = committed
                ? AGE_XOX_SLOT_UNLOADING
                : AGE_XOX_SLOT_ACTIVE;
        }
        age_xox_loader_unlock(loader);
    }
    age_xox_update_release(loader, &update);
    age_xox_blob_snapshot_release(loader, blob_snapshot, blob_size);
    return status;
}

uint32_t age_xox_loader_module_count(struct age_xox_loader *loader)
{
    uint32_t count = 0;
    uint32_t index;

    if (!loader)
        return 0;
    if (age_xox_loader_lock(loader) != AGE_OK)
        return 0;
    for (index = 0; index < loader->max_modules; ++index) {
        if (loader->slots[index].in_use)
            ++count;
    }
    age_xox_loader_unlock(loader);
    return count;
}

age_status_t age_xox_loader_list(
    struct age_xox_loader *loader,
    struct age_xox_module_info *entries,
    uint32_t capacity,
    uint32_t *count_out,
    uint32_t *total_out)
{
    uint32_t count = 0;
    uint32_t total = 0;
    uint32_t index;
    age_status_t status;

    if (!loader || (capacity && !entries) || !count_out || !total_out)
        return AGE_EINVAL;
    *count_out = 0;
    *total_out = 0;
    status = age_xox_loader_lock(loader);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < loader->max_modules; ++index) {
        struct age_xox_loader_slot *slot = &loader->slots[index];
        struct age_xox_module_info *entry;
        uint32_t module_state;

        if (!slot->in_use)
            continue;
        ++total;
        if (count >= capacity)
            continue;
        status = age_module_get_state(loader->core, slot->module_id,
                                        &module_state);
        if (status != AGE_OK)
            goto out;
        entry = &entries[count++];
        age_memset(entry, 0, sizeof(*entry));
        entry->module_id = slot->module_id;
        entry->state = module_state;
        entry->manifest_flags = slot->manifest_flags;
        entry->identity = slot->identity;
        age_memcpy(entry->name, slot->name, sizeof(entry->name));
        entry->capabilities = slot->capabilities;
        entry->watchdog_timeout_ns = slot->watchdog_timeout_ns;
    }
    status = AGE_OK;
out:
    age_xox_loader_unlock(loader);
    if (status != AGE_OK)
        return status;
    *count_out = count;
    *total_out = total;
    return AGE_OK;
}
