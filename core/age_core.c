#include "age_internal.h"

static bool age_size_multiply(size_t left, size_t right, size_t *result)
{
    if (left != 0 && right > ((size_t)-1) / left)
        return false;
    *result = left * right;
    return true;
}

static void *age_alloc_array(struct age_core *core, size_t count,
                               size_t element_size)
{
    size_t size;
    void *address;

    if (!age_size_multiply(count, element_size, &size))
        return NULL;
    address = core->host.alloc(core->host.context, size, sizeof(void *));
    if (address)
        age_memset(address, 0, size);
    return address;
}

void *age_memset(void *destination, int value, size_t size)
{
    uint8_t *output = destination;

    while (size--)
        *output++ = (uint8_t)value;
    return destination;
}

void *age_memcpy(void *destination, const void *source, size_t size)
{
    uint8_t *output = destination;
    const uint8_t *input = source;

    while (size--)
        *output++ = *input++;
    return destination;
}

int age_memcmp(const void *left, const void *right, size_t size)
{
    const uint8_t *a = left;
    const uint8_t *b = right;

    while (size--) {
        if (*a != *b)
            return (int)*a - (int)*b;
        ++a;
        ++b;
    }
    return 0;
}

size_t age_strnlen(const char *string, size_t maximum)
{
    size_t length = 0;

    if (!string)
        return 0;
    while (length < maximum && string[length])
        ++length;
    return length;
}

bool age_uuid_equal(const struct age_uuid *left,
                      const struct age_uuid *right)
{
    return left && right &&
           age_memcmp(left->bytes, right->bytes, sizeof(left->bytes)) == 0;
}

bool age_identity_equal(const struct age_identity *left,
                          const struct age_identity *right)
{
    return left && right && age_uuid_equal(&left->uuid, &right->uuid) &&
           age_memcmp(left->build_hash, right->build_hash,
                       sizeof(left->build_hash)) == 0;
}

age_status_t age_lock(struct age_core *core, struct age_spinlock *lock)
{
    uint32_t spins;

    if (!core || !lock || !core->config.quiesce_spin_limit)
        return AGE_EINVAL;
    for (spins = 0; spins < core->config.quiesce_spin_limit; ++spins) {
        if (!__atomic_test_and_set(&lock->value, __ATOMIC_ACQUIRE))
            return AGE_OK;
        if (core->host.relax)
            core->host.relax(core->host.context);
    }
    __atomic_fetch_add(&core->lock_timeouts, 1U, __ATOMIC_RELAXED);
    age_log_message(core, 4U, "lock: core lock acquisition timed out");
    return AGE_ETIMEOUT;
}

void age_unlock(struct age_spinlock *lock)
{
    __atomic_clear(&lock->value, __ATOMIC_RELEASE);
}

age_status_t age_dispatch_enter(struct age_core *core,
                                    uint64_t *epoch_out)
{
    uint32_t spins = 0;

    if (!core || !epoch_out)
        return AGE_EINVAL;
    for (;;) {
        uint64_t before;
        uint64_t after;

        if (__atomic_load_n(&core->panic_active, __ATOMIC_ACQUIRE))
            return AGE_EPANIC;
        before = __atomic_load_n(&core->dispatch_epoch, __ATOMIC_ACQUIRE);
        if (before & 1U)
            goto retry;
        __atomic_add_fetch(&core->inflight_calls, 1, __ATOMIC_ACQ_REL);
        after = __atomic_load_n(&core->dispatch_epoch, __ATOMIC_ACQUIRE);
        if (before == after && !(after & 1U)) {
            *epoch_out = after;
            return AGE_OK;
        }
        __atomic_sub_fetch(&core->inflight_calls, 1, __ATOMIC_ACQ_REL);
retry:
        if (++spins >= core->config.quiesce_spin_limit)
            return AGE_ETIMEOUT;
        if (core->host.relax)
            core->host.relax(core->host.context);
    }
}

void age_dispatch_leave(struct age_core *core)
{
    if (core)
        __atomic_sub_fetch(&core->inflight_calls, 1, __ATOMIC_RELEASE);
}

age_status_t age_dispatch_quiesce(struct age_core *core,
                                      uint64_t *epoch_out)
{
    uint64_t epoch;
    uint32_t spins = 0;

    if (!core || !epoch_out)
        return AGE_EINVAL;
    epoch = __atomic_load_n(&core->dispatch_epoch, __ATOMIC_ACQUIRE);
    if (epoch & 1U)
        return AGE_ESTATE;
    __atomic_store_n(&core->dispatch_epoch, epoch + 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&core->inflight_calls, __ATOMIC_ACQUIRE) != 0) {
        if (++spins >= core->config.quiesce_spin_limit) {
            __atomic_store_n(&core->dispatch_epoch, epoch, __ATOMIC_RELEASE);
            return AGE_ETIMEOUT;
        }
        if (core->host.relax)
            core->host.relax(core->host.context);
    }
    *epoch_out = epoch;
    return AGE_OK;
}

void age_dispatch_resume(struct age_core *core, uint64_t epoch)
{
    __atomic_store_n(&core->dispatch_epoch, epoch + 2, __ATOMIC_RELEASE);
}

uint64_t age_now(struct age_core *core)
{
    if (core->host.time_ns)
        return core->host.time_ns(core->host.context);
    return 0;
}

void age_log_message(struct age_core *core, uint32_t level,
                       const char *message)
{
    if (core->host.log)
        core->host.log(core->host.context, level, message);
}

struct age_module_slot *age_find_module(struct age_core *core,
                                            age_module_id_t module_id)
{
    uint32_t index;

    if (!core || !module_id)
        return NULL;
    for (index = 0; index < core->config.max_modules; ++index) {
        if (__atomic_load_n(&core->modules[index].in_use, __ATOMIC_ACQUIRE) &&
            core->modules[index].id == module_id)
            return &core->modules[index];
    }
    return NULL;
}

struct age_service_slot *age_find_service(
    struct age_core *core,
    const struct age_uuid *uuid,
    uint16_t interface_major,
    uint32_t *slot_out)
{
    uint32_t index;

    if (!core || !uuid)
        return NULL;
    for (index = 0; index < core->config.max_services; ++index) {
        struct age_service_slot *service = &core->services[index];

        if (service->in_use &&
            age_uuid_equal(&service->descriptor.uuid, uuid) &&
            age_version_major(service->descriptor.interface_version) ==
                interface_major) {
            if (slot_out)
                *slot_out = index;
            return service;
        }
    }
    return NULL;
}

struct age_method_slot *age_find_method(struct age_service_slot *service,
                                            uint32_t method_id)
{
    uint32_t index;

    if (!service)
        return NULL;
    for (index = 0; index < service->method_count; ++index) {
        if (service->methods[index].in_use &&
            service->methods[index].method_id == method_id)
            return &service->methods[index];
    }
    return NULL;
}

struct age_patch_record *age_find_patch(struct age_core *core,
                                            age_patch_id_t patch_id)
{
    uint32_t index;

    if (!core || !patch_id)
        return NULL;
    for (index = 0; index < core->config.max_active_patches; ++index) {
        if (core->patches[index].in_use &&
            core->patches[index].patch_id == patch_id)
            return &core->patches[index];
    }
    return NULL;
}

void age_core_default_config(struct age_core_config *config)
{
    if (!config)
        return;
    age_memset(config, 0, sizeof(*config));
    config->struct_size = sizeof(*config);
    config->max_modules = 64;
    config->max_services = 32;
    config->max_methods_per_service = 32;
    config->max_patch_layers_per_method = 8;
    config->max_active_patches = 32;
    config->max_execution_slots = 32;
    config->max_call_depth = 16;
    config->quiesce_spin_limit = 1000000;
    config->max_async_requests = 64;
    config->max_async_request_size = 4096;
    config->max_async_response_size = 4096;
    config->max_threads = 256;
}

static bool age_config_valid(const struct age_core_config *config)
{
    return config && config->struct_size >= sizeof(*config) &&
           config->max_modules >= 2 && config->max_services != 0 &&
           config->max_methods_per_service != 0 &&
           config->max_patch_layers_per_method != 0 &&
           config->max_active_patches != 0 &&
           config->max_active_patches <= AGE_LEDGER_MAX_ENTRIES &&
           config->max_execution_slots != 0 && config->max_call_depth != 0 &&
           config->quiesce_spin_limit != 0 &&
           config->max_async_requests != 0 &&
           config->max_async_request_size != 0 &&
           config->max_async_response_size != 0 &&
           config->max_threads != 0;
}

static void age_core_free_allocations(struct age_core *core)
{
    size_t count;

    if (!core)
        return;
    if (core->threads)
        core->host.free(core->host.context, core->threads,
                        core->config.max_threads * sizeof(*core->threads));
    if (core->async_response_storage)
        core->host.free(core->host.context, core->async_response_storage,
                        (size_t)core->config.max_async_requests *
                            core->config.max_async_response_size);
    if (core->async_request_storage)
        core->host.free(core->host.context, core->async_request_storage,
                        (size_t)core->config.max_async_requests *
                            core->config.max_async_request_size);
    if (core->async_slots)
        core->host.free(core->host.context, core->async_slots,
                        core->config.max_async_requests *
                            sizeof(*core->async_slots));
    count = (size_t)core->config.max_execution_slots *
            core->config.max_call_depth;
    if (core->frames)
        core->host.free(core->host.context, core->frames,
                        count * sizeof(*core->frames));
    if (core->execution)
        core->host.free(core->host.context, core->execution,
                        core->config.max_execution_slots *
                            sizeof(*core->execution));
    if (core->patches)
        core->host.free(core->host.context, core->patches,
                        core->config.max_active_patches *
                            sizeof(*core->patches));
    count = (size_t)core->config.max_services *
            core->config.max_methods_per_service *
            core->config.max_patch_layers_per_method;
    if (core->layers)
        core->host.free(core->host.context, core->layers,
                        count * sizeof(*core->layers));
    count = (size_t)core->config.max_services *
            core->config.max_methods_per_service;
    if (core->methods)
        core->host.free(core->host.context, core->methods,
                        count * sizeof(*core->methods));
    if (core->services)
        core->host.free(core->host.context, core->services,
                        core->config.max_services * sizeof(*core->services));
    if (core->modules)
        core->host.free(core->host.context, core->modules,
                        core->config.max_modules * sizeof(*core->modules));
}

static age_status_t age_core_allocate(struct age_core *core)
{
    size_t method_count;
    size_t layer_count;
    size_t frame_count;
    size_t async_request_bytes;
    size_t async_response_bytes;

    if (!age_size_multiply(core->config.max_services,
                             core->config.max_methods_per_service,
                             &method_count) ||
        !age_size_multiply(method_count,
                             core->config.max_patch_layers_per_method,
                             &layer_count) ||
        !age_size_multiply(core->config.max_execution_slots,
                             core->config.max_call_depth, &frame_count))
        return AGE_EINVAL;
    if (!age_size_multiply(core->config.max_async_requests,
                             core->config.max_async_request_size,
                             &async_request_bytes) ||
        !age_size_multiply(core->config.max_async_requests,
                             core->config.max_async_response_size,
                             &async_response_bytes))
        return AGE_EINVAL;

    core->modules = age_alloc_array(core, core->config.max_modules,
                                      sizeof(*core->modules));
    core->services = age_alloc_array(core, core->config.max_services,
                                       sizeof(*core->services));
    core->methods = age_alloc_array(core, method_count,
                                      sizeof(*core->methods));
    core->layers = age_alloc_array(core, layer_count,
                                     sizeof(*core->layers));
    core->patches = age_alloc_array(core, core->config.max_active_patches,
                                      sizeof(*core->patches));
    core->execution = age_alloc_array(core,
                                        core->config.max_execution_slots,
                                        sizeof(*core->execution));
    core->frames = age_alloc_array(core, frame_count,
                                     sizeof(*core->frames));
    core->async_slots = age_alloc_array(core,
                                          core->config.max_async_requests,
                                          sizeof(*core->async_slots));
    core->async_request_storage = age_alloc_array(core, async_request_bytes,
                                                    sizeof(uint8_t));
    core->async_response_storage = age_alloc_array(
        core, async_response_bytes, sizeof(uint8_t));
    core->threads = age_alloc_array(core, core->config.max_threads,
                                      sizeof(*core->threads));
    if (!core->modules || !core->services || !core->methods || !core->layers ||
        !core->patches || !core->execution || !core->frames ||
        !core->async_slots || !core->async_request_storage ||
        !core->async_response_storage || !core->threads)
        return AGE_ENOMEM;
    return AGE_OK;
}

static void age_core_bind_storage(struct age_core *core)
{
    uint32_t service_index;
    uint32_t method_index;
    uint32_t execution_index;
    uint32_t async_index;

    for (service_index = 0; service_index < core->config.max_services;
         ++service_index) {
        struct age_service_slot *service = &core->services[service_index];

        service->methods = &core->methods[
            (size_t)service_index * core->config.max_methods_per_service];
        for (method_index = 0;
             method_index < core->config.max_methods_per_service;
             ++method_index) {
            size_t flat_method =
                (size_t)service_index * core->config.max_methods_per_service +
                method_index;
            service->methods[method_index].layers = &core->layers[
                flat_method * core->config.max_patch_layers_per_method];
        }
    }
    for (execution_index = 0;
         execution_index < core->config.max_execution_slots;
         ++execution_index) {
        core->execution[execution_index].frames = &core->frames[
            (size_t)execution_index * core->config.max_call_depth];
    }
    for (async_index = 0; async_index < core->config.max_async_requests;
         ++async_index) {
        core->async_slots[async_index].request =
            core->async_request_storage +
            (size_t)async_index * core->config.max_async_request_size;
        core->async_slots[async_index].response =
            core->async_response_storage +
            (size_t)async_index * core->config.max_async_response_size;
    }
}

static void age_core_register_nucleus(struct age_core *core)
{
    struct age_module_slot *module = &core->modules[0];

    module->in_use = true;
    module->state = AGE_MODULE_ACTIVE;
    module->id = AGE_NUCLEUS_MODULE_ID;
    module->descriptor.abi_version = AGE_ABI_VERSION;
    module->descriptor.struct_size = sizeof(module->descriptor);
    module->descriptor.capabilities = AGE_CAP_PUBLISH_SERVICE |
                                      AGE_CAP_PATCH_MODULE |
                                      AGE_CAP_PATCH_FRAMEWORK |
                                      AGE_CAP_PANIC;
    age_memcpy(module->descriptor.name, "age.nucleus", 14);
}

age_status_t age_core_create(const struct age_host_ops *host,
                                 const struct age_core_config *config,
                                 struct age_core **core_out)
{
    struct age_core *core;
    age_status_t status;

    if (!host || !config || !core_out || !host->alloc || !host->free ||
        host->struct_size < sizeof(*host) ||
        age_version_major(host->abi_version) != AGE_ABI_MAJOR ||
        !age_config_valid(config))
        return AGE_EINVAL;
    core = host->alloc(host->context, sizeof(*core), sizeof(void *));
    if (!core)
        return AGE_ENOMEM;
    age_memset(core, 0, sizeof(*core));
    age_memcpy(&core->host, host, sizeof(*host));
    age_memcpy(&core->config, config, sizeof(*config));
    status = age_core_allocate(core);
    if (status != AGE_OK) {
        age_core_free_allocations(core);
        host->free(host->context, core, sizeof(*core));
        return status;
    }
    age_core_bind_storage(core);
    core->next_module_id = AGE_NUCLEUS_MODULE_ID + 1;
    core->next_patch_id = 1;
    age_scheduler_init(core);
    age_core_register_nucleus(core);
    status = age_ledger_load(core);
    if (status != AGE_OK) {
        age_core_free_allocations(core);
        host->free(host->context, core, sizeof(*core));
        return status;
    }
    *core_out = core;
    return AGE_OK;
}

void age_core_destroy(struct age_core *core)
{
    struct age_host_ops host;

    if (!core)
        return;
    age_memcpy(&host, &core->host, sizeof(host));
    __atomic_store_n(&core->panic_active, 1, __ATOMIC_RELEASE);
    age_core_free_allocations(core);
    age_memset(core, 0, sizeof(*core));
    host.free(host.context, core, sizeof(*core));
}

age_status_t age_core_prepare_shutdown(struct age_core *core)
{
    uint32_t index;
    uint64_t epoch;
    age_status_t status;

    if (!core)
        return AGE_EINVAL;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    for (index = 1; index < core->config.max_modules; ++index) {
        if (core->modules[index].in_use) {
            age_unlock(&core->management_lock);
            return AGE_EBUSY;
        }
    }
    for (index = 0; index < core->config.max_active_patches; ++index) {
        if (core->patches[index].in_use) {
            age_unlock(&core->management_lock);
            return AGE_EBUSY;
        }
    }
    __atomic_store_n(&core->panic_active, 1, __ATOMIC_RELEASE);
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK)
        __atomic_store_n(&core->panic_active, 0, __ATOMIC_RELEASE);
    age_unlock(&core->management_lock);
    return status;
}

static bool age_module_descriptor_valid(
    const struct age_module_descriptor *descriptor)
{
    return descriptor && descriptor->struct_size >= sizeof(*descriptor) &&
           age_version_major(descriptor->abi_version) == AGE_ABI_MAJOR &&
           age_strnlen(descriptor->name, AGE_NAME_MAX) < AGE_NAME_MAX;
}

age_status_t age_module_register(
    struct age_core *core,
    const struct age_module_descriptor *descriptor,
    age_module_id_t *module_id_out)
{
    struct age_module_slot *free_slot = NULL;
    uint32_t index;
    age_status_t status;

    if (!core || !module_id_out || !age_module_descriptor_valid(descriptor))
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    if (age_ledger_quarantined(core, &descriptor->identity)) {
        age_unlock(&core->management_lock);
        return AGE_EQUARANTINED;
    }
    for (index = 1; index < core->config.max_modules; ++index) {
        struct age_module_slot *module = &core->modules[index];

        if (!module->in_use && !free_slot)
            free_slot = module;
        if (module->in_use &&
            age_identity_equal(&module->descriptor.identity,
                                 &descriptor->identity)) {
            age_unlock(&core->management_lock);
            return AGE_EEXIST;
        }
    }
    if (!free_slot) {
        age_unlock(&core->management_lock);
        return AGE_ENOSPC;
    }
    age_memset(free_slot, 0, sizeof(*free_slot));
    free_slot->state = AGE_MODULE_ACTIVE;
    free_slot->id = core->next_module_id++;
    free_slot->last_heartbeat_ns = age_now(core);
    age_memcpy(&free_slot->descriptor, descriptor, sizeof(*descriptor));
    __atomic_store_n(&free_slot->in_use, true, __ATOMIC_RELEASE);
    *module_id_out = free_slot->id;
    age_unlock(&core->management_lock);
    return AGE_OK;
}

static bool age_module_has_resources(struct age_core *core,
                                       age_module_id_t module_id)
{
    uint32_t index;

    for (index = 0; index < core->config.max_services; ++index) {
        if (core->services[index].in_use &&
            core->services[index].provider_module == module_id)
            return true;
    }
    for (index = 0; index < core->config.max_active_patches; ++index) {
        if (core->patches[index].in_use &&
            core->patches[index].patch_module == module_id)
            return true;
    }
    if (age_process_owner_busy(core, module_id))
        return true;
    return false;
}

age_status_t age_module_unregister(struct age_core *core,
                                       age_module_id_t module_id)
{
    struct age_module_slot *module;
    uint32_t previous_state;
    uint64_t epoch;
    age_status_t status;

    if (!core || module_id == AGE_NUCLEUS_MODULE_ID)
        return AGE_EINVAL;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    module = age_find_module(core, module_id);
    if (!module) {
        age_unlock(&core->management_lock);
        return AGE_ENOENT;
    }
    if (age_module_has_resources(core, module_id)) {
        age_unlock(&core->management_lock);
        return AGE_EBUSY;
    }
    previous_state = module->state;
    module->state = AGE_MODULE_QUIESCING;
    status = age_async_cancel_module(core, module_id);
    if (status != AGE_OK) {
        module->state = previous_state;
        age_unlock(&core->management_lock);
        return status;
    }
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK) {
        module->state = previous_state;
        age_unlock(&core->management_lock);
        return status;
    }
    age_memset(module, 0, sizeof(*module));
    age_dispatch_resume(core, epoch);
    age_unlock(&core->management_lock);
    return AGE_OK;
}

age_status_t age_module_quarantine(
    struct age_core *core,
    age_module_id_t module_id,
    const struct age_fault_report *fault)
{
    struct age_module_slot *module;
    age_status_t status;

    if (!core || module_id == AGE_NUCLEUS_MODULE_ID)
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    module = age_find_module(core, module_id);
    if (!module) {
        age_unlock(&core->management_lock);
        return AGE_ENOENT;
    }
    module->state = AGE_MODULE_QUARANTINED;
    status = age_ledger_add_quarantine(core, &module->descriptor.identity);
    if (status == AGE_OK)
        status = age_ledger_save(core);
    age_unlock(&core->management_lock);
    if (status == AGE_OK) {
        age_log_message(core, AGE_LOG_ERROR,
                          fault && fault->reason ==
                                       AGE_FAULT_WATCHDOG_TIMEOUT
                              ? "module quarantined after watchdog timeout"
                              : "module quarantined after execution fault");
    }
    return status;
}

age_status_t age_module_get_state(struct age_core *core,
                                      age_module_id_t module_id,
                                      uint32_t *state_out)
{
    struct age_module_slot *module;
    age_status_t status;

    if (!core || !state_out)
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    module = age_find_module(core, module_id);
    if (!module) {
        age_unlock(&core->management_lock);
        return AGE_ENOENT;
    }
    *state_out = module->state;
    age_unlock(&core->management_lock);
    return AGE_OK;
}

age_status_t age_module_watchdog_configure(struct age_core *core,
                                               age_module_id_t module_id,
                                               uint64_t timeout_ns)
{
    struct age_module_slot *module;
    age_status_t status;

    if (!core || module_id == AGE_NUCLEUS_MODULE_ID)
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    module = age_find_module(core, module_id);
    if (!module || module->state != AGE_MODULE_ACTIVE) {
        age_unlock(&core->management_lock);
        return AGE_ENOENT;
    }
    module->watchdog_timeout_ns = timeout_ns;
    module->last_heartbeat_ns = age_now(core);
    age_unlock(&core->management_lock);
    return AGE_OK;
}

age_status_t age_module_heartbeat(struct age_core *core,
                                      age_module_id_t module_id)
{
    struct age_module_slot *module;
    age_status_t status;

    if (!core)
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    module = age_find_module(core, module_id);
    if (!module || module->state != AGE_MODULE_ACTIVE) {
        age_unlock(&core->management_lock);
        return AGE_ENOENT;
    }
    module->last_heartbeat_ns = age_now(core);
    age_unlock(&core->management_lock);
    return AGE_OK;
}

static bool age_module_watchdog_expired(
    const struct age_module_slot *module,
    uint64_t now)
{
    return module->in_use && module->state == AGE_MODULE_ACTIVE &&
           module->watchdog_timeout_ns && now >= module->last_heartbeat_ns &&
           now - module->last_heartbeat_ns > module->watchdog_timeout_ns;
}

age_status_t age_core_watchdog_poll(struct age_core *core)
{
    struct age_fault_report fault;
    uint64_t now;
    uint32_t index;
    age_status_t status;

    if (!core)
        return AGE_EINVAL;
    if (__atomic_load_n(&core->panic_active, __ATOMIC_ACQUIRE))
        return AGE_EPANIC;
    age_memset(&fault, 0, sizeof(fault));
    now = age_now(core);
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < core->config.max_execution_slots; ++index) {
            struct age_execution_state *state = &core->execution[index];
            struct age_execution_frame *frame;
            struct age_module_slot *module;
            uint32_t depth =
                __atomic_load_n(&state->depth, __ATOMIC_ACQUIRE);

            if (!depth || depth > core->config.max_call_depth)
                continue;
            frame = &state->frames[depth - 1];
            module = age_find_module(core, frame->provider_module);
            if (!module || !module->watchdog_timeout_ns ||
                now < frame->entry_time_ns ||
                now - frame->entry_time_ns <= module->watchdog_timeout_ns)
                continue;
            fault.reason = AGE_FAULT_WATCHDOG_TIMEOUT;
            fault.suspected_module = frame->provider_module;
            fault.suspected_patch = frame->patch_id;
            break;
    }
    if (!fault.suspected_module) {
        for (index = 1; index < core->config.max_modules; ++index) {
            if (age_module_watchdog_expired(&core->modules[index], now)) {
                fault.reason = AGE_FAULT_WATCHDOG_TIMEOUT;
                fault.suspected_module = core->modules[index].id;
                break;
            }
        }
    }
    age_unlock(&core->management_lock);
    if (!fault.suspected_module)
        return AGE_OK;
    /* A module that stopped refreshing its watchdog is a module fault, not a
     * core invariant violation: quarantine it so a single stalled module cannot
     * reset the whole device. Execution-time faults already take this path in
     * the resident executor. */
    return age_module_quarantine(core, fault.suspected_module, &fault);
}

struct age_execution_frame *age_execution_push(
    struct age_core *core,
    const struct age_service_ref *service_ref,
    const struct age_service_slot *service,
    const struct age_method_slot *method,
    uint32_t *slot_out)
{
    uint32_t slot = 0;
    uint32_t depth;
    struct age_execution_state *state;
    struct age_execution_frame *frame;

    if (core->host.execution_slot)
        slot = core->host.execution_slot(core->host.context);
    if (slot >= core->config.max_execution_slots)
        return NULL;
    state = &core->execution[slot];
    depth = __atomic_load_n(&state->depth, __ATOMIC_ACQUIRE);
    if (depth >= core->config.max_call_depth)
        return NULL;
    frame = &state->frames[depth];
    age_memset(frame, 0, sizeof(*frame));
    frame->caller_module = service_ref->consumer_module;
    frame->provider_module = service->provider_module;
    frame->service_uuid = service->descriptor.uuid;
    frame->method_id = method->method_id;
    frame->generation = method->generation;
    frame->entry_time_ns = age_now(core);
    __atomic_store_n(&state->depth, depth + 1, __ATOMIC_RELEASE);
    *slot_out = slot;
    return frame;
}

void age_execution_pop(struct age_core *core, uint32_t slot)
{
    struct age_execution_state *state;

    if (!core || slot >= core->config.max_execution_slots)
        return;
    state = &core->execution[slot];
    {
        uint32_t depth = __atomic_load_n(&state->depth, __ATOMIC_ACQUIRE);

        if (depth)
            __atomic_store_n(&state->depth, depth - 1, __ATOMIC_RELEASE);
    }
}

struct age_execution_frame *age_execution_current(struct age_core *core,
                                                       uint32_t *slot_out)
{
    uint32_t slot = 0;
    struct age_execution_state *state;

    if (!core)
        return NULL;
    if (core->host.execution_slot)
        slot = core->host.execution_slot(core->host.context);
    if (slot >= core->config.max_execution_slots)
        return NULL;
    state = &core->execution[slot];
    {
        uint32_t depth = __atomic_load_n(&state->depth, __ATOMIC_ACQUIRE);

        if (!depth || depth > core->config.max_call_depth)
            return NULL;
        if (slot_out)
            *slot_out = slot;
        return &state->frames[depth - 1];
    }
}

bool age_execution_active(struct age_core *core)
{
    return age_execution_current(core, NULL) != NULL;
}
