#ifndef AGE_ASYNC_H
#define AGE_ASYNC_H

#include "age/xox_abi.h"
#include "age/scheduler.h"

struct age_core;

typedef uint64_t age_async_ticket_t;

#define AGE_ASYNC_PRIORITY_MAX AGE_SCHEDULER_PRIORITY_MAX

struct age_async_claim {
    age_async_ticket_t ticket;
    struct age_uuid service_uuid;
    uint32_t interface_version;
    uint32_t method_id;
    age_module_id_t consumer_module;
    age_module_id_t provider_module;
    uint32_t priority;
    uint32_t worker_id;
    uint64_t enqueue_sequence;
    const void *request;
    size_t request_size;
    size_t response_capacity;
};

age_status_t age_async_submit(
    struct age_core *core,
    const struct age_service_ref *service,
    uint32_t method_id,
    const void *request,
    size_t request_size,
    size_t response_capacity,
    age_async_ticket_t *ticket_out);
age_status_t age_async_submit_priority(
    struct age_core *core,
    const struct age_service_ref *service,
    uint32_t method_id,
    uint32_t priority,
    const void *request,
    size_t request_size,
    size_t response_capacity,
    age_async_ticket_t *ticket_out);
age_status_t age_async_claim_next(struct age_core *core,
                                      struct age_async_claim *claim_out);
age_status_t age_async_claim_next_for_worker(
    struct age_core *core,
    uint32_t worker_id,
    struct age_async_claim *claim_out);
age_status_t age_async_configure_workers(struct age_core *core,
                                             uint32_t worker_count);
age_status_t age_async_complete(struct age_core *core,
                                    age_async_ticket_t ticket,
                                    age_status_t call_status,
                                    const void *response,
                                    size_t response_size);
age_status_t age_async_take(struct age_core *core,
                                age_module_id_t consumer_module,
                                age_async_ticket_t ticket,
                                void *response,
                                size_t *response_size,
                                age_status_t *call_status_out);
age_status_t age_async_cancel_module(struct age_core *core,
                                         age_module_id_t module_id);

#endif
