#include "age_internal.h"

struct age_dispatch_cursor {
    struct age_core *core;
    struct age_service_slot *service;
    struct age_method_slot *method;
    struct age_call_context *call;
    struct age_execution_frame *frame;
    uint32_t layer_index;
};

static bool age_methods_valid(const struct age_service_descriptor *service,
                                const struct age_method_descriptor *methods,
                                uint32_t method_count)
{
    uint32_t left;
    uint32_t right;

    if (!methods || !method_count)
        return false;
    for (left = 0; left < method_count; ++left) {
        if (!methods[left].method_id ||
            (!methods[left].implementation &&
             !(service->flags & AGE_SERVICE_ASYNC)))
            return false;
        for (right = left + 1; right < method_count; ++right) {
            if (methods[left].method_id == methods[right].method_id)
                return false;
        }
    }
    return true;
}

static const struct age_method_descriptor *age_method_descriptor_find(
    const struct age_method_descriptor *methods,
    uint32_t method_count,
    uint32_t method_id)
{
    uint32_t index;

    for (index = 0; index < method_count; ++index) {
        if (methods[index].method_id == method_id)
            return &methods[index];
    }
    return NULL;
}

static struct age_service_slot *age_free_service(struct age_core *core,
                                                      uint32_t *slot_out)
{
    uint32_t index;

    for (index = 0; index < core->config.max_services; ++index) {
        if (!core->services[index].in_use) {
            if (slot_out)
                *slot_out = index;
            return &core->services[index];
        }
    }
    return NULL;
}

static void age_reset_method(struct age_method_slot *method)
{
    struct age_patch_layer *layers = method->layers;

    age_memset(method, 0, sizeof(*method));
    method->layers = layers;
}

static age_status_t age_service_validate_update(
    struct age_core *core,
    struct age_service_slot *service,
    age_module_id_t provider_module,
    const struct age_service_descriptor *descriptor,
    const struct age_method_descriptor *methods,
    uint32_t method_count)
{
    uint32_t index;

    if (method_count > core->config.max_methods_per_service)
        return AGE_ENOSPC;
    if (!service)
        return AGE_OK;
    if (service->provider_module != provider_module)
        return AGE_EPERM;
    if (descriptor->interface_version < service->descriptor.interface_version)
        return AGE_EVERSION;
    if (descriptor->flags != service->descriptor.flags ||
        descriptor->required_capabilities !=
            service->descriptor.required_capabilities)
        return AGE_EVERSION;
    for (index = 0; index < service->method_count; ++index) {
        if (!age_method_descriptor_find(methods, method_count,
                                          service->methods[index].method_id))
            return AGE_EVERSION;
    }
    return AGE_OK;
}

static void age_service_apply_methods(
    struct age_service_slot *service,
    const struct age_method_descriptor *methods,
    uint32_t method_count)
{
    uint32_t index;

    for (index = 0; index < method_count; ++index) {
        struct age_method_slot *method =
            age_find_method(service, methods[index].method_id);

        if (!method) {
            method = &service->methods[service->method_count++];
            age_reset_method(method);
            method->in_use = true;
            method->method_id = methods[index].method_id;
            method->generation = 1;
        } else {
            ++method->generation;
        }
        method->implementation = methods[index].implementation;
        method->implementation_context = methods[index].implementation_context;
    }
}

static void age_service_snapshot_capture(
    const struct age_service_slot *service,
    const struct age_service_descriptor *candidate,
    struct age_service_snapshot *snapshot)
{
    uint32_t index;

    snapshot->valid = true;
    snapshot->existed = service != NULL;
    snapshot->method_count = service ? service->method_count : 0U;
    if (!service) {
        snapshot->provider_module = 0;
        snapshot->descriptor = *candidate;
        return;
    }
    snapshot->provider_module = service->provider_module;
    snapshot->descriptor = service->descriptor;
    for (index = 0; index < service->method_count; ++index) {
        snapshot->methods[index].method_id =
            service->methods[index].method_id;
        snapshot->methods[index].flags = 0;
        snapshot->methods[index].implementation =
            service->methods[index].implementation;
        snapshot->methods[index].implementation_context =
            service->methods[index].implementation_context;
    }
}

age_status_t age_service_handover(
    struct age_core *core,
    age_module_id_t previous_provider,
    age_module_id_t next_provider,
    const struct age_service_descriptor *descriptor,
    const struct age_method_descriptor *methods,
    uint32_t method_count,
    struct age_service_snapshot *snapshot)
{
    struct age_module_slot *provider;
    struct age_service_slot *service;
    uint32_t service_slot = 0;
    uint64_t epoch;
    age_status_t status;

    if (!core || !previous_provider || !next_provider ||
        previous_provider == next_provider || !descriptor || !snapshot ||
        snapshot->valid || snapshot->method_capacity < method_count ||
        descriptor->flags & ~(AGE_SERVICE_PATCHABLE |
                              AGE_SERVICE_FRAMEWORK |
                              AGE_SERVICE_ASYNC) ||
        ((descriptor->flags & AGE_SERVICE_ASYNC) &&
         (descriptor->flags & (AGE_SERVICE_PATCHABLE |
                               AGE_SERVICE_FRAMEWORK))) ||
        !age_methods_valid(descriptor, methods, method_count) ||
        !age_version_major(descriptor->interface_version))
        return AGE_EINVAL;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    provider = age_find_module(core, next_provider);
    if (!provider || provider->state != AGE_MODULE_ACTIVE) {
        status = AGE_ENOENT;
        goto out_unlock;
    }
    if (!(provider->descriptor.capabilities & AGE_CAP_PUBLISH_SERVICE)) {
        status = AGE_EPERM;
        goto out_unlock;
    }
    service = age_find_service(
        core, &descriptor->uuid,
        age_version_major(descriptor->interface_version), &service_slot);
    if (service && service->provider_module != previous_provider) {
        status = AGE_EPERM;
        goto out_unlock;
    }
    status = age_service_validate_update(core, service, previous_provider,
                                           descriptor, methods,
                                           method_count);
    if (status != AGE_OK)
        goto out_unlock;
    if (!service) {
        service = age_free_service(core, &service_slot);
        if (!service) {
            status = AGE_ENOSPC;
            goto out_unlock;
        }
    }
    if (snapshot->method_capacity < (service->in_use
                                         ? service->method_count
                                         : 0U)) {
        status = AGE_ENOSPC;
        goto out_unlock;
    }
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK)
        goto out_unlock;
    if (age_async_service_busy(core, service_slot,
                                 service->slot_generation)) {
        age_dispatch_resume(core, epoch);
        status = AGE_EBUSY;
        goto out_unlock;
    }
    age_service_snapshot_capture(service->in_use ? service : NULL,
                                   descriptor, snapshot);
    if (!service->in_use) {
        struct age_method_slot *method_storage = service->methods;
        uint32_t next_generation = service->slot_generation + 1U;

        age_memset(service, 0, sizeof(*service));
        service->methods = method_storage;
        service->slot_generation = next_generation ? next_generation : 1U;
        service->in_use = true;
    }
    service->provider_module = next_provider;
    age_memcpy(&service->descriptor, descriptor, sizeof(*descriptor));
    age_service_apply_methods(service, methods, method_count);
    age_dispatch_resume(core, epoch);
    status = AGE_OK;
out_unlock:
    age_unlock(&core->management_lock);
    return status;
}

age_status_t age_service_restore(
    struct age_core *core,
    age_module_id_t current_provider,
    const struct age_service_snapshot *snapshot)
{
    struct age_service_slot *service;
    uint32_t service_slot = 0;
    uint64_t epoch;
    uint32_t index;
    age_status_t status;

    if (!core || !current_provider || !snapshot || !snapshot->valid)
        return AGE_EINVAL;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    service = age_find_service(
        core, &snapshot->descriptor.uuid,
        age_version_major(snapshot->descriptor.interface_version),
        &service_slot);
    if (!service || service->provider_module != current_provider) {
        status = AGE_ESTATE;
        goto out_unlock;
    }
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK)
        goto out_unlock;
    if (age_async_service_busy(core, service_slot,
                                 service->slot_generation)) {
        age_dispatch_resume(core, epoch);
        status = AGE_EBUSY;
        goto out_unlock;
    }
    if (!snapshot->existed) {
        for (index = 0; index < service->method_count; ++index) {
            if (service->methods[index].layer_count) {
                age_dispatch_resume(core, epoch);
                status = AGE_EBUSY;
                goto out_unlock;
            }
        }
        {
            struct age_method_slot *method_storage = service->methods;
            uint32_t generation = service->slot_generation + 1U;

            for (index = 0;
                 index < core->config.max_methods_per_service; ++index)
                age_reset_method(&method_storage[index]);
            age_memset(service, 0, sizeof(*service));
            service->methods = method_storage;
            service->slot_generation = generation ? generation : 1U;
        }
    } else {
        for (index = 0; index < snapshot->method_count; ++index) {
            if (!age_find_method(service,
                                   snapshot->methods[index].method_id)) {
                age_dispatch_resume(core, epoch);
                status = AGE_ECORRUPT;
                goto out_unlock;
            }
        }
        for (index = snapshot->method_count;
             index < service->method_count; ++index) {
            if (service->methods[index].layer_count) {
                age_dispatch_resume(core, epoch);
                status = AGE_EBUSY;
                goto out_unlock;
            }
            age_reset_method(&service->methods[index]);
        }
        for (index = 0; index < snapshot->method_count; ++index) {
            struct age_method_slot *method =
                age_find_method(service,
                                  snapshot->methods[index].method_id);

            method->implementation =
                snapshot->methods[index].implementation;
            method->implementation_context =
                snapshot->methods[index].implementation_context;
            ++method->generation;
        }
        service->method_count = snapshot->method_count;
        service->provider_module = snapshot->provider_module;
        service->descriptor = snapshot->descriptor;
    }
    age_dispatch_resume(core, epoch);
    status = AGE_OK;
out_unlock:
    age_unlock(&core->management_lock);
    return status;
}

age_status_t age_service_publish(
    struct age_core *core,
    age_module_id_t provider_module,
    const struct age_service_descriptor *descriptor,
    const struct age_method_descriptor *methods,
    uint32_t method_count)
{
    struct age_module_slot *provider;
    struct age_service_slot *service;
    uint32_t service_slot = 0;
    uint64_t epoch;
    age_status_t status;

    if (!core || !descriptor ||
        !descriptor->name || !descriptor->description ||
        age_strnlen(descriptor->name, AGE_SERVICE_NAME_MAX) == 0U ||
        age_strnlen(descriptor->name, AGE_SERVICE_NAME_MAX) >=
            AGE_SERVICE_NAME_MAX ||
        age_strnlen(descriptor->description, AGE_SERVICE_DESC_MAX) == 0U ||
        age_strnlen(descriptor->description, AGE_SERVICE_DESC_MAX) >=
            AGE_SERVICE_DESC_MAX ||
        descriptor->flags & ~(AGE_SERVICE_PATCHABLE |
                              AGE_SERVICE_FRAMEWORK |
                              AGE_SERVICE_ASYNC) ||
        ((descriptor->flags & AGE_SERVICE_ASYNC) &&
         (descriptor->flags & (AGE_SERVICE_PATCHABLE |
                               AGE_SERVICE_FRAMEWORK))) ||
        !age_methods_valid(descriptor, methods, method_count) ||
        age_version_major(descriptor->interface_version) == 0)
        return AGE_EINVAL;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    provider = age_find_module(core, provider_module);
    if (!provider || provider->state != AGE_MODULE_ACTIVE) {
        status = AGE_ENOENT;
        goto out_unlock;
    }
    if (provider_module != AGE_NUCLEUS_MODULE_ID &&
        !(provider->descriptor.capabilities & AGE_CAP_PUBLISH_SERVICE)) {
        status = AGE_EPERM;
        goto out_unlock;
    }
    service = age_find_service(core, &descriptor->uuid,
                                 age_version_major(
                                     descriptor->interface_version),
                                 &service_slot);
    status = age_service_validate_update(core, service, provider_module,
                                           descriptor, methods, method_count);
    if (status != AGE_OK)
        goto out_unlock;
    if (!service) {
        service = age_free_service(core, &service_slot);
        if (!service) {
            status = AGE_ENOSPC;
            goto out_unlock;
        }
    }
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK)
        goto out_unlock;
    if (age_async_service_busy(core, (uint32_t)(service - core->services),
                                 service->slot_generation)) {
        age_dispatch_resume(core, epoch);
        status = AGE_EBUSY;
        goto out_unlock;
    }
    if (!service->in_use) {
        struct age_method_slot *method_storage = service->methods;
        uint32_t next_generation = service->slot_generation + 1;

        age_memset(service, 0, sizeof(*service));
        service->methods = method_storage;
        service->slot_generation = next_generation ? next_generation : 1;
        service->in_use = true;
        service->provider_module = provider_module;
    }
    age_memcpy(&service->descriptor, descriptor,
                 sizeof(service->descriptor));
    age_service_apply_methods(service, methods, method_count);
    age_memset(service->name, 0, sizeof(service->name));
    age_memset(service->description, 0, sizeof(service->description));
    age_memcpy(service->name, descriptor->name,
                 age_strnlen(descriptor->name, AGE_SERVICE_NAME_MAX));
    age_memcpy(service->description, descriptor->description,
                 age_strnlen(descriptor->description, AGE_SERVICE_DESC_MAX));
    age_dispatch_resume(core, epoch);
    status = AGE_OK;
out_unlock:
    age_unlock(&core->management_lock);
    return status;
}

age_status_t age_service_unpublish(struct age_core *core,
                                       age_module_id_t provider_module,
                                       const struct age_uuid *service_uuid,
                                       uint16_t interface_major)
{
    struct age_service_slot *service;
    struct age_method_slot *method_storage;
    uint32_t index;
    uint32_t generation;
    uint64_t epoch;
    age_status_t status;

    if (!core || !service_uuid || !interface_major)
        return AGE_EINVAL;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    service = age_find_service(core, service_uuid, interface_major, NULL);
    if (!service) {
        status = AGE_ENOENT;
        goto out_unlock;
    }
    if (service->provider_module != provider_module) {
        status = AGE_EPERM;
        goto out_unlock;
    }
    for (index = 0; index < service->method_count; ++index) {
        if (service->methods[index].layer_count) {
            status = AGE_EBUSY;
            goto out_unlock;
        }
    }
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK)
        goto out_unlock;
    status = age_async_cancel_service(
        core, (uint32_t)(service - core->services),
        service->slot_generation);
    if (status != AGE_OK) {
        age_dispatch_resume(core, epoch);
        goto out_unlock;
    }
    method_storage = service->methods;
    generation = service->slot_generation + 1;
    for (index = 0; index < core->config.max_methods_per_service; ++index)
        age_reset_method(&method_storage[index]);
    age_memset(service, 0, sizeof(*service));
    service->methods = method_storage;
    service->slot_generation = generation ? generation : 1;
    age_dispatch_resume(core, epoch);
    status = AGE_OK;
out_unlock:
    age_unlock(&core->management_lock);
    return status;
}

age_status_t age_service_acquire(
    struct age_core *core,
    age_module_id_t consumer_module,
    const struct age_uuid *service_uuid,
    uint32_t minimum_version,
    struct age_service_ref *service_out)
{
    struct age_module_slot *consumer;
    struct age_service_slot *service;
    uint32_t slot;
    uint64_t epoch;
    age_status_t status;

    if (!core || !service_uuid || !service_out ||
        !age_version_major(minimum_version))
        return AGE_EINVAL;
    status = age_dispatch_enter(core, &epoch);
    if (status != AGE_OK)
        return status;
    (void)epoch;
    consumer = age_find_module(core, consumer_module);
    service = age_find_service(core, service_uuid,
                                 age_version_major(minimum_version), &slot);
    if (!consumer || consumer->state != AGE_MODULE_ACTIVE) {
        status = AGE_ENOENT;
    } else if (!service) {
        status = AGE_ENOENT;
    } else if (service->descriptor.interface_version < minimum_version) {
        status = AGE_EVERSION;
    } else if ((consumer->descriptor.capabilities &
                service->descriptor.required_capabilities) !=
               service->descriptor.required_capabilities) {
        status = AGE_EPERM;
    } else {
        age_memset(service_out, 0, sizeof(*service_out));
        service_out->slot = slot;
        service_out->slot_generation = service->slot_generation;
        service_out->interface_version = service->descriptor.interface_version;
        service_out->consumer_module = consumer_module;
        status = AGE_OK;
    }
    age_dispatch_leave(core);
    return status;
}

static age_status_t age_dispatch_next(void *next_context,
                                          const void *request,
                                          size_t request_size,
                                          void *response,
                                          size_t *response_size);

static age_status_t age_invoke_patch(
    struct age_dispatch_cursor *cursor,
    struct age_patch_layer *layer,
    age_next_fn next,
    void *next_context,
    const void *request,
    size_t request_size,
    void *response,
    size_t *response_size)
{
    struct age_module_slot *patch_module =
        age_find_module(cursor->core, layer->patch_module);
    age_patch_id_t previous_patch = cursor->call->patch_id;
    age_module_id_t previous_provider = cursor->call->provider_module;
    age_status_t status;

    if (!patch_module || patch_module->state != AGE_MODULE_ACTIVE)
        return patch_module &&
                       patch_module->state == AGE_MODULE_QUARANTINED
                   ? AGE_EQUARANTINED
                   : AGE_ESTALE;
    cursor->call->patch_id = layer->patch_id;
    cursor->call->provider_module = layer->patch_module;
    cursor->frame->patch_id = layer->patch_id;
    cursor->frame->provider_module = layer->patch_module;
    if (layer->patch_module != AGE_NUCLEUS_MODULE_ID &&
        (cursor->core->host.capabilities &
         AGE_HOST_CAP_GUARDED_EXECUTION) &&
        cursor->core->host.invoke_module) {
        const uint64_t arguments[8] = {
            (uint64_t)(uintptr_t)cursor->call,
            (uint64_t)(uintptr_t)layer->implementation_context,
            (uint64_t)(uintptr_t)next,
            (uint64_t)(uintptr_t)next_context,
            (uint64_t)(uintptr_t)request,
            (uint64_t)request_size,
            (uint64_t)(uintptr_t)response,
            (uint64_t)(uintptr_t)response_size,
        };

        status = cursor->core->host.invoke_module(
            cursor->core->host.context, layer->patch_module,
            (uintptr_t)layer->implementation, arguments, 8U);
    } else {
        status = layer->implementation(
            cursor->call, layer->implementation_context, next, next_context,
            request, request_size, response, response_size);
    }
    cursor->call->patch_id = previous_patch;
    cursor->call->provider_module = previous_provider;
    cursor->frame->patch_id = previous_patch;
    cursor->frame->provider_module = previous_provider;
    return status;
}

static struct age_patch_layer *age_replacement_layer(
    struct age_method_slot *method)
{
    uint32_t index;

    for (index = 0; index < method->layer_count; ++index) {
        if (method->layers[index].mode == AGE_PATCH_REPLACE)
            return &method->layers[index];
    }
    return NULL;
}

static age_status_t age_invoke_terminal(
    struct age_dispatch_cursor *cursor,
    const void *request,
    size_t request_size,
    void *response,
    size_t *response_size)
{
    struct age_module_slot *provider = age_find_module(
        cursor->core, cursor->service->provider_module);
    struct age_patch_layer *replacement =
        age_replacement_layer(cursor->method);

    if (replacement) {
        struct age_module_slot *patch_module =
            age_find_module(cursor->core, replacement->patch_module);

        if (patch_module && patch_module->state == AGE_MODULE_ACTIVE)
            return age_invoke_patch(cursor, replacement, NULL, NULL, request,
                                      request_size, response, response_size);
    }
    if (!provider || provider->state != AGE_MODULE_ACTIVE)
        return provider && provider->state == AGE_MODULE_QUARANTINED
                   ? AGE_EQUARANTINED
                   : AGE_ESTALE;
    if (cursor->service->provider_module != AGE_NUCLEUS_MODULE_ID &&
        (cursor->core->host.capabilities &
         AGE_HOST_CAP_GUARDED_EXECUTION) &&
        cursor->core->host.invoke_module) {
        const uint64_t arguments[8] = {
            (uint64_t)(uintptr_t)cursor->call,
            (uint64_t)(uintptr_t)cursor->method->implementation_context,
            (uint64_t)(uintptr_t)request,
            (uint64_t)request_size,
            (uint64_t)(uintptr_t)response,
            (uint64_t)(uintptr_t)response_size,
            0,
            0,
        };

        return cursor->core->host.invoke_module(
            cursor->core->host.context, cursor->service->provider_module,
            (uintptr_t)cursor->method->implementation, arguments, 6U);
    }
    return cursor->method->implementation(
        cursor->call, cursor->method->implementation_context, request,
        request_size, response, response_size);
}

static age_status_t age_dispatch_next(void *next_context,
                                          const void *request,
                                          size_t request_size,
                                          void *response,
                                          size_t *response_size)
{
    struct age_dispatch_cursor *cursor = next_context;

    while (cursor->layer_index < cursor->method->layer_count) {
        struct age_patch_layer *layer =
            &cursor->method->layers[cursor->layer_index++];

        struct age_module_slot *patch_module =
            age_find_module(cursor->core, layer->patch_module);

        /* A guarded hook fault quarantines its owner; bypass only that layer. */
        if (!patch_module || patch_module->state != AGE_MODULE_ACTIVE)
            continue;
        if (layer->mode == AGE_PATCH_REPLACE)
            continue;
        if (layer->mode == AGE_PATCH_BEFORE) {
            age_status_t status = age_invoke_patch(
                cursor, layer, NULL, NULL, request, request_size, response,
                response_size);

            if (status != AGE_OK) {
                struct age_module_slot *owner =
                    age_find_module(cursor->core, layer->patch_module);

                if (owner && owner->state == AGE_MODULE_QUARANTINED)
                    continue;
                return status;
            }
            continue;
        }
        if (layer->mode == AGE_PATCH_AFTER) {
            age_status_t status = age_dispatch_next(
                cursor, request, request_size, response, response_size);

            if (status != AGE_OK) {
                struct age_module_slot *owner =
                    age_find_module(cursor->core, layer->patch_module);

                if (owner && owner->state == AGE_MODULE_QUARANTINED)
                    continue;
                return status;
            }
            return age_invoke_patch(cursor, layer, NULL, NULL, request,
                                      request_size, response, response_size);
        }
        if (layer->mode == AGE_PATCH_WRAP) {
            age_status_t status = age_invoke_patch(
                cursor, layer, age_dispatch_next, cursor, request, request_size,
                response, response_size);

            if (status != AGE_OK) {
                struct age_module_slot *owner =
                    age_find_module(cursor->core, layer->patch_module);

                if (owner && owner->state == AGE_MODULE_QUARANTINED)
                    continue;
            }
            return status;
        }
        return AGE_ECORRUPT;
    }
    return age_invoke_terminal(cursor, request, request_size, response,
                                 response_size);
}

age_status_t age_service_call(
    struct age_core *core,
    const struct age_service_ref *service_ref,
    uint32_t method_id,
    const void *request,
    size_t request_size,
    void *response,
    size_t *response_size)
{
    struct age_service_slot *service;
    struct age_method_slot *method;
    struct age_module_slot *consumer;
    struct age_execution_frame *frame;
    struct age_call_context call;
    struct age_dispatch_cursor cursor;
    uint32_t execution_slot;
    uint64_t epoch;
    age_status_t status;

    if (!core || !service_ref || !method_id ||
        service_ref->slot >= core->config.max_services)
        return AGE_EINVAL;
    status = age_dispatch_enter(core, &epoch);
    if (status != AGE_OK)
        return status;
    service = &core->services[service_ref->slot];
    consumer = age_find_module(core, service_ref->consumer_module);
    if (!service->in_use ||
        service->slot_generation != service_ref->slot_generation ||
        !consumer || consumer->state != AGE_MODULE_ACTIVE) {
        status = AGE_ESTALE;
        goto out_leave;
    }
    if (service->descriptor.flags & AGE_SERVICE_ASYNC) {
        status = AGE_ENOTSUP;
        goto out_leave;
    }
    method = age_find_method(service, method_id);
    if (!method) {
        status = AGE_ENOENT;
        goto out_leave;
    }
    frame = age_execution_push(core, service_ref, service, method,
                                 &execution_slot);
    if (!frame) {
        status = AGE_ESTATE;
        goto out_leave;
    }
    age_memset(&call, 0, sizeof(call));
    call.caller_module = service_ref->consumer_module;
    call.provider_module = service->provider_module;
    call.service_uuid = service->descriptor.uuid;
    call.interface_version = service->descriptor.interface_version;
    call.method_id = method_id;
    call.service_generation = method->generation;
    call.entry_time_ns = frame->entry_time_ns;
    call.execution_slot = execution_slot;
    call.call_depth = __atomic_load_n(&core->execution[execution_slot].depth,
                                      __ATOMIC_ACQUIRE);

    cursor.core = core;
    cursor.service = service;
    cursor.method = method;
    cursor.call = &call;
    cursor.frame = frame;
    cursor.layer_index = 0;
    status = age_dispatch_next(&cursor, request, request_size, response,
                                 response_size);
    age_execution_pop(core, execution_slot);
out_leave:
    age_dispatch_leave(core);
    return status;
}

age_status_t age_service_generation(
    struct age_core *core,
    const struct age_uuid *service_uuid,
    uint16_t interface_major,
    uint32_t method_id,
    uint64_t *generation_out)
{
    struct age_service_slot *service;
    struct age_method_slot *method;
    uint64_t epoch;
    age_status_t status;

    if (!core || !service_uuid || !interface_major || !method_id ||
        !generation_out)
        return AGE_EINVAL;
    status = age_dispatch_enter(core, &epoch);
    if (status != AGE_OK)
        return status;
    (void)epoch;
    service = age_find_service(core, service_uuid, interface_major, NULL);
    method = age_find_method(service, method_id);
    if (!method) {
        status = AGE_ENOENT;
    } else {
        *generation_out = method->generation;
        status = AGE_OK;
    }
    age_dispatch_leave(core);
    return status;
}

age_status_t age_service_list(struct age_core *core,
                                  struct age_service_info *entries,
                                  uint32_t capacity,
                                  uint32_t *count_out,
                                  uint32_t *total_out)
{
    uint32_t index;
    uint32_t index2;
    uint32_t count = 0;
    uint32_t total = 0;
    age_status_t status;

    if (!core || (capacity && !entries) || !count_out || !total_out)
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < core->config.max_services; ++index) {
        const struct age_service_slot *service = &core->services[index];
        struct age_service_info *entry;

        if (!service->in_use)
            continue;
        ++total;
        if (count >= capacity)
            continue;
        entry = &entries[count++];
        entry->uuid = service->descriptor.uuid;
        entry->interface_version = service->descriptor.interface_version;
        entry->provider_module = service->provider_module;
        entry->method_count = service->method_count;
        entry->flags = service->descriptor.flags;
        for (index2 = 0; index2 < AGE_SERVICE_NAME_MAX; ++index2)
            entry->name[index2] = service->name[index2];
        for (index2 = 0; index2 < AGE_SERVICE_DESC_MAX; ++index2)
            entry->description[index2] = service->description[index2];
    }
    age_unlock(&core->management_lock);
    *count_out = count;
    *total_out = total;
    return AGE_OK;
}
