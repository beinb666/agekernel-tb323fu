#include "age_internal.h"

static void age_async_slot_reset(struct age_async_slot *slot)
{
    uint8_t *request = slot->request;
    uint8_t *response = slot->response;
    uint32_t generation = slot->generation;

    age_memset(slot, 0, sizeof(*slot));
    slot->request = request;
    slot->response = response;
    slot->generation = generation;
}

static struct age_async_slot *age_async_ticket_slot(
    struct age_core *core,
    age_async_ticket_t ticket)
{
    uint32_t encoded_index = (uint32_t)ticket;
    struct age_async_slot *slot;

    if (!encoded_index || encoded_index > core->config.max_async_requests)
        return NULL;
    slot = &core->async_slots[encoded_index - 1U];
    if (slot->state == AGE_ASYNC_FREE || slot->ticket != ticket)
        return NULL;
    return slot;
}

bool age_async_service_busy(struct age_core *core,
                              uint32_t service_slot,
                              uint32_t service_generation)
{
    uint32_t index;
    bool busy = false;

    if (age_lock(core, &core->async_lock) != AGE_OK)
        return true;
    for (index = 0; index < core->config.max_async_requests; ++index) {
        struct age_async_slot *slot = &core->async_slots[index];

        if (slot->state != AGE_ASYNC_FREE &&
            slot->service_slot == service_slot &&
            slot->service_generation == service_generation) {
            busy = true;
            break;
        }
    }
    age_unlock(&core->async_lock);
    return busy;
}

age_status_t age_async_cancel_service(struct age_core *core,
                                          uint32_t service_slot,
                                          uint32_t service_generation)
{
    uint32_t index;
    age_status_t status;

    status = age_lock(core, &core->async_lock);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < core->config.max_async_requests; ++index) {
        struct age_async_slot *slot = &core->async_slots[index];

        if (slot->state == AGE_ASYNC_CLAIMED &&
            slot->service_slot == service_slot &&
            slot->service_generation == service_generation) {
            age_unlock(&core->async_lock);
            return AGE_EBUSY;
        }
    }
    for (index = 0; index < core->config.max_async_requests; ++index) {
        struct age_async_slot *slot = &core->async_slots[index];

        if (slot->state != AGE_ASYNC_FREE &&
            slot->service_slot == service_slot &&
            slot->service_generation == service_generation)
            age_async_slot_reset(slot);
    }
    age_unlock(&core->async_lock);
    return AGE_OK;
}

age_status_t age_async_submit_priority(
    struct age_core *core,
    const struct age_service_ref *service_ref,
    uint32_t method_id,
    uint32_t priority,
    const void *request,
    size_t request_size,
    size_t response_capacity,
    age_async_ticket_t *ticket_out)
{
    struct age_service_slot *service;
    struct age_module_slot *consumer;
    struct age_async_slot *slot = NULL;
    uint64_t epoch;
    uint32_t index;
    age_status_t status;

    if (!core || !service_ref || !method_id || !ticket_out ||
        priority > AGE_ASYNC_PRIORITY_MAX ||
        (request_size && !request) ||
        request_size > core->config.max_async_request_size ||
        response_capacity > core->config.max_async_response_size ||
        service_ref->slot >= core->config.max_services)
        return AGE_EINVAL;
    status = age_dispatch_enter(core, &epoch);
    if (status != AGE_OK)
        return status;
    (void)epoch;
    service = &core->services[service_ref->slot];
    consumer = age_find_module(core, service_ref->consumer_module);
    if (!service->in_use ||
        service->slot_generation != service_ref->slot_generation ||
        !consumer || consumer->state != AGE_MODULE_ACTIVE) {
        status = AGE_ESTALE;
        goto out_leave;
    }
    if (!(service->descriptor.flags & AGE_SERVICE_ASYNC)) {
        status = AGE_ENOTSUP;
        goto out_leave;
    }
    if (!age_find_method(service, method_id)) {
        status = AGE_ENOENT;
        goto out_leave;
    }

    status = age_lock(core, &core->async_lock);
    if (status != AGE_OK)
        goto out_leave;
    for (index = 0; index < core->config.max_async_requests; ++index) {
        if (core->async_slots[index].state == AGE_ASYNC_FREE) {
            slot = &core->async_slots[index];
            break;
        }
    }
    if (!slot) {
        status = AGE_ENOSPC;
        age_unlock(&core->async_lock);
        goto out_leave;
    }
    ++slot->generation;
    if (!slot->generation)
        ++slot->generation;
    slot->ticket = ((uint64_t)slot->generation << 32) | (index + 1U);
    slot->service_uuid = service->descriptor.uuid;
    slot->interface_version = service->descriptor.interface_version;
    slot->method_id = method_id;
    slot->service_slot = service_ref->slot;
    slot->service_generation = service_ref->slot_generation;
    slot->consumer_module = service_ref->consumer_module;
    slot->provider_module = service->provider_module;
    slot->priority = priority;
    slot->claimed_worker = UINT32_MAX;
    slot->enqueue_sequence = age_scheduler_enqueue_locked(core);
    slot->request_size = request_size;
    slot->response_capacity = response_capacity;
    if (request_size)
        age_memcpy(slot->request, request, request_size);
    slot->state = AGE_ASYNC_QUEUED;
    *ticket_out = slot->ticket;
    age_unlock(&core->async_lock);
    status = AGE_OK;
out_leave:
    age_dispatch_leave(core);
    if (status == AGE_OK && core->host.async_notify)
        core->host.async_notify(core->host.context);
    return status;
}

age_status_t age_async_submit(
    struct age_core *core,
    const struct age_service_ref *service_ref,
    uint32_t method_id,
    const void *request,
    size_t request_size,
    size_t response_capacity,
    age_async_ticket_t *ticket_out)
{
    return age_async_submit_priority(core, service_ref, method_id, 0U,
                                       request, request_size,
                                       response_capacity, ticket_out);
}

age_status_t age_async_claim_next(struct age_core *core,
                                      struct age_async_claim *claim_out)
{
    return age_async_claim_next_for_worker(core, 0U, claim_out);
}

age_status_t age_async_claim_next_for_worker(
    struct age_core *core,
    uint32_t worker_id,
    struct age_async_claim *claim_out)
{
    uint32_t slot_index;
    struct age_async_slot *slot;
    age_status_t status;

    if (!core || !claim_out)
        return AGE_EINVAL;
    status = age_lock(core, &core->async_lock);
    if (status != AGE_OK)
        return status;
    status = age_scheduler_claim_locked(core, worker_id, &slot_index);
    if (status == AGE_OK) {
        slot = &core->async_slots[slot_index];
        age_memset(claim_out, 0, sizeof(*claim_out));
        claim_out->ticket = slot->ticket;
        claim_out->service_uuid = slot->service_uuid;
        claim_out->interface_version = slot->interface_version;
        claim_out->method_id = slot->method_id;
        claim_out->consumer_module = slot->consumer_module;
        claim_out->provider_module = slot->provider_module;
        claim_out->priority = slot->priority;
        claim_out->worker_id = slot->claimed_worker;
        claim_out->enqueue_sequence = slot->enqueue_sequence;
        claim_out->request = slot->request;
        claim_out->request_size = slot->request_size;
        claim_out->response_capacity = slot->response_capacity;
        age_unlock(&core->async_lock);
        return AGE_OK;
    }
    age_unlock(&core->async_lock);
    return status;
}

age_status_t age_async_configure_workers(struct age_core *core,
                                             uint32_t worker_count)
{
    return age_scheduler_configure_workers(core, worker_count);
}

age_status_t age_async_complete(struct age_core *core,
                                    age_async_ticket_t ticket,
                                    age_status_t call_status,
                                    const void *response,
                                    size_t response_size)
{
    struct age_async_slot *slot;
    age_status_t status;

    if (!core || !ticket || (response_size && !response))
        return AGE_EINVAL;
    status = age_lock(core, &core->async_lock);
    if (status != AGE_OK)
        return status;
    slot = age_async_ticket_slot(core, ticket);
    if (!slot) {
        age_unlock(&core->async_lock);
        return AGE_ESTALE;
    }
    if (slot->state != AGE_ASYNC_CLAIMED) {
        age_unlock(&core->async_lock);
        return AGE_ESTATE;
    }
    if (response_size > slot->response_capacity) {
        age_unlock(&core->async_lock);
        return AGE_ENOSPC;
    }
    if (response_size)
        age_memcpy(slot->response, response, response_size);
    slot->response_size = response_size;
    slot->call_status = call_status;
    slot->state = AGE_ASYNC_COMPLETE;
    age_unlock(&core->async_lock);
    return AGE_OK;
}

age_status_t age_async_take(struct age_core *core,
                                age_module_id_t consumer_module,
                                age_async_ticket_t ticket,
                                void *response,
                                size_t *response_size,
                                age_status_t *call_status_out)
{
    struct age_async_slot *slot;
    size_t capacity;
    age_status_t status;

    if (!core || !consumer_module || !ticket || !response_size ||
        !call_status_out)
        return AGE_EINVAL;
    capacity = *response_size;
    status = age_lock(core, &core->async_lock);
    if (status != AGE_OK)
        return status;
    slot = age_async_ticket_slot(core, ticket);
    if (!slot || slot->consumer_module != consumer_module) {
        age_unlock(&core->async_lock);
        return AGE_ESTALE;
    }
    if (slot->state != AGE_ASYNC_COMPLETE) {
        age_unlock(&core->async_lock);
        return AGE_EPENDING;
    }
    *response_size = slot->response_size;
    if (capacity < slot->response_size || (slot->response_size && !response)) {
        age_unlock(&core->async_lock);
        return AGE_ENOSPC;
    }
    if (slot->response_size)
        age_memcpy(response, slot->response, slot->response_size);
    *call_status_out = slot->call_status;
    age_async_slot_reset(slot);
    age_unlock(&core->async_lock);
    return AGE_OK;
}

age_status_t age_async_cancel_module(struct age_core *core,
                                         age_module_id_t module_id)
{
    uint32_t index;
    age_status_t status;

    if (!core || !module_id)
        return AGE_EINVAL;
    status = age_lock(core, &core->async_lock);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < core->config.max_async_requests; ++index) {
        struct age_async_slot *slot = &core->async_slots[index];

        if (slot->state == AGE_ASYNC_CLAIMED &&
            (slot->consumer_module == module_id ||
             slot->provider_module == module_id)) {
            age_unlock(&core->async_lock);
            return AGE_EBUSY;
        }
    }
    for (index = 0; index < core->config.max_async_requests; ++index) {
        struct age_async_slot *slot = &core->async_slots[index];

        if (slot->state != AGE_ASYNC_FREE &&
            (slot->consumer_module == module_id ||
             slot->provider_module == module_id))
            age_async_slot_reset(slot);
    }
    age_unlock(&core->async_lock);
    return AGE_OK;
}
