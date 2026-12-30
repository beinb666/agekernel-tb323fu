#include "age_internal.h"

void age_scheduler_init(struct age_core *core)
{
    if (!core)
        return;
    core->scheduler.policy = AGE_SCHEDULER_STRICT_PRIORITY_FIFO;
    core->scheduler.worker_count = 1U;
}

uint64_t age_scheduler_enqueue_locked(struct age_core *core)
{
    ++core->scheduler.enqueue_sequence;
    if (!core->scheduler.enqueue_sequence)
        ++core->scheduler.enqueue_sequence;
    return core->scheduler.enqueue_sequence;
}

age_status_t age_scheduler_claim_locked(struct age_core *core,
                                            uint32_t worker_id,
                                            uint32_t *slot_index_out)
{
    uint32_t scanned;
    uint32_t best_index = UINT32_MAX;
    uint32_t best_priority = 0U;
    uint64_t best_sequence = UINT64_MAX;

    if (!core || !slot_index_out || !core->scheduler.worker_count ||
        worker_id >= core->scheduler.worker_count)
        return AGE_EINVAL;
    if (core->scheduler.policy != AGE_SCHEDULER_STRICT_PRIORITY_FIFO)
        return AGE_ESTATE;
    for (scanned = 0; scanned < core->config.max_async_requests; ++scanned) {
        uint32_t index = (core->scheduler.claim_cursor + scanned) %
                         core->config.max_async_requests;
        struct age_async_slot *slot = &core->async_slots[index];

        if (slot->state != AGE_ASYNC_QUEUED)
            continue;
        if (best_index == UINT32_MAX || slot->priority > best_priority ||
            (slot->priority == best_priority &&
             slot->enqueue_sequence < best_sequence)) {
            best_index = index;
            best_priority = slot->priority;
            best_sequence = slot->enqueue_sequence;
        }
    }
    if (best_index == UINT32_MAX)
        return AGE_ENOENT;
    core->async_slots[best_index].state = AGE_ASYNC_CLAIMED;
    core->async_slots[best_index].claimed_worker = worker_id;
    core->scheduler.claim_cursor = (best_index + 1U) %
                                   core->config.max_async_requests;
    *slot_index_out = best_index;
    return AGE_OK;
}

age_status_t age_scheduler_configure_workers(struct age_core *core,
                                                 uint32_t worker_count)
{
    uint32_t index;
    age_status_t status;

    if (!core || !worker_count || worker_count > core->config.max_async_requests)
        return AGE_EINVAL;
    status = age_lock(core, &core->async_lock);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < core->config.max_async_requests; ++index) {
        const struct age_async_slot *slot = &core->async_slots[index];

        if (slot->state == AGE_ASYNC_CLAIMED &&
            slot->claimed_worker >= worker_count) {
            age_unlock(&core->async_lock);
            return AGE_EBUSY;
        }
    }
    core->scheduler.worker_count = worker_count;
    age_unlock(&core->async_lock);
    return AGE_OK;
}
