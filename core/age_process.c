#include "age_internal.h"

#define AGE_PROCESS_HANDLE_TYPE_SHIFT 56U
#define AGE_PROCESS_HANDLE_GENERATION_SHIFT 32U
#define AGE_PROCESS_HANDLE_GENERATION_MASK 0x00ffffffU
#define AGE_PROCESS_HANDLE_INDEX_MASK 0xffffffffULL
#define AGE_PROCESS_OWNER_MASK 0x00ffffffffffffffULL

enum age_process_handle_type {
    AGE_PROCESS_HANDLE_PROCESS = 1,
    AGE_PROCESS_HANDLE_THREAD = 2,
};

static uint32_t age_process_next_generation(uint32_t generation)
{
    generation = (generation + 1U) &
                 AGE_PROCESS_HANDLE_GENERATION_MASK;
    return generation ? generation : 1U;
}

static age_process_id_t age_process_id(age_module_id_t owner_module)
{
    if (!owner_module || owner_module > AGE_PROCESS_OWNER_MASK)
        return 0;
    return ((uint64_t)AGE_PROCESS_HANDLE_PROCESS <<
            AGE_PROCESS_HANDLE_TYPE_SHIFT) |
           owner_module;
}

static age_module_id_t age_process_owner(age_process_id_t process_id)
{
    if ((uint8_t)(process_id >> AGE_PROCESS_HANDLE_TYPE_SHIFT) !=
        AGE_PROCESS_HANDLE_PROCESS)
        return 0;
    return process_id & AGE_PROCESS_OWNER_MASK;
}

static age_thread_id_t age_thread_id(uint32_t generation,
                                         uint32_t index)
{
    return ((uint64_t)AGE_PROCESS_HANDLE_THREAD <<
            AGE_PROCESS_HANDLE_TYPE_SHIFT) |
           ((uint64_t)generation <<
            AGE_PROCESS_HANDLE_GENERATION_SHIFT) |
           ((uint64_t)index + 1U);
}

static bool age_thread_decode(age_thread_id_t thread_id,
                                uint32_t capacity,
                                uint32_t *index_out,
                                uint32_t *generation_out)
{
    uint64_t encoded_index = thread_id & AGE_PROCESS_HANDLE_INDEX_MASK;
    uint32_t generation = (uint32_t)(
        (thread_id >> AGE_PROCESS_HANDLE_GENERATION_SHIFT) &
        AGE_PROCESS_HANDLE_GENERATION_MASK);

    if ((uint8_t)(thread_id >> AGE_PROCESS_HANDLE_TYPE_SHIFT) !=
            AGE_PROCESS_HANDLE_THREAD ||
        !encoded_index || encoded_index > capacity || !generation)
        return false;
    if (index_out)
        *index_out = (uint32_t)encoded_index - 1U;
    if (generation_out)
        *generation_out = generation;
    return true;
}

static uint64_t age_thread_enqueue_locked(struct age_core *core)
{
    ++core->process_scheduler.enqueue_sequence;
    if (!core->process_scheduler.enqueue_sequence)
        ++core->process_scheduler.enqueue_sequence;
    return core->process_scheduler.enqueue_sequence;
}

static struct age_thread_slot *age_thread_find_locked(
    struct age_core *core,
    age_thread_id_t thread_id,
    age_module_id_t owner_module)
{
    uint32_t index;
    uint32_t generation;
    struct age_thread_slot *thread;

    if (!age_thread_decode(thread_id, core->config.max_threads,
                             &index, &generation))
        return NULL;
    thread = &core->threads[index];
    if (!thread->in_use || thread->generation != generation ||
        thread->id != thread_id || thread->owner_module != owner_module)
        return NULL;
    return thread;
}

static void age_thread_make_runnable_locked(struct age_core *core,
                                              struct age_thread_slot *thread)
{
    thread->state = AGE_THREAD_RUNNABLE;
    thread->wake_deadline_ns = 0;
    thread->wait_key = 0;
    thread->enqueue_sequence = age_thread_enqueue_locked(core);
}

static void age_thread_clear(struct age_thread_slot *thread)
{
    uint32_t generation = thread->generation;

    age_memset(thread, 0, sizeof(*thread));
    thread->generation = generation;
}

static age_status_t age_thread_request_locked(
    struct age_core *core,
    age_module_id_t owner_module,
    age_thread_id_t thread_id,
    uint32_t action,
    struct age_thread_slot **thread_out)
{
    struct age_thread_slot *thread = age_thread_find_locked(
        core, thread_id, owner_module);

    if (!thread)
        return AGE_ENOENT;
    if (core->process_scheduler.current_thread != thread_id ||
        thread->state != AGE_THREAD_RUNNING)
        return AGE_ESTATE;
    if (thread->requested_action != AGE_THREAD_ACTION_NONE)
        return AGE_EBUSY;
    thread->requested_action = action;
    if (thread_out)
        *thread_out = thread;
    return AGE_OK;
}

age_status_t age_process_self(struct age_core *core,
                                  age_module_id_t owner_module,
                                  age_process_id_t *process_out)
{
    struct age_module_slot *module;
    age_process_id_t process_id;

    if (!core || !owner_module || !process_out)
        return AGE_EINVAL;
    *process_out = 0;
    module = age_find_module(core, owner_module);
    if (!module)
        return AGE_ENOENT;
    if (module->state != AGE_MODULE_ACTIVE)
        return AGE_ESTATE;
    process_id = age_process_id(owner_module);
    if (!process_id)
        return AGE_ENOSPC;
    *process_out = process_id;
    return AGE_OK;
}

age_status_t age_process_get_info(
    struct age_core *core,
    age_module_id_t owner_module,
    age_process_id_t process_id,
    struct age_process_info *info_out)
{
    struct age_module_slot *module;
    uint32_t thread_count = 0;
    uint32_t index;
    age_status_t status;

    if (!core || !owner_module || !process_id || !info_out)
        return AGE_EINVAL;
    if (age_process_owner(process_id) != owner_module)
        return AGE_ENOENT;
    module = age_find_module(core, owner_module);
    if (!module)
        return AGE_ENOENT;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < core->config.max_threads; ++index) {
        if (core->threads[index].in_use &&
            core->threads[index].owner_module == owner_module)
            ++thread_count;
    }
    age_memset(info_out, 0, sizeof(*info_out));
    info_out->process_id = process_id;
    info_out->owner_module = owner_module;
    info_out->state = AGE_PROCESS_ACTIVE;
    info_out->thread_count = thread_count;
    age_unlock(&core->process_lock);
    return AGE_OK;
}

age_status_t age_thread_create(struct age_core *core,
                                   age_module_id_t owner_module,
                                   uintptr_t entry,
                                   uintptr_t user_context,
                                   uint32_t priority,
                                   age_thread_id_t *thread_out)
{
    struct age_module_slot *module;
    struct age_thread_slot *free_slot = NULL;
    age_process_id_t process_id;
    uint32_t free_index = 0;
    uint32_t index;
    age_status_t status;

    if (!core || !owner_module || !entry || !thread_out ||
        priority > AGE_THREAD_PRIORITY_MAX)
        return AGE_EINVAL;
    *thread_out = 0;
    module = age_find_module(core, owner_module);
    if (!module)
        return AGE_ENOENT;
    if (module->state != AGE_MODULE_ACTIVE)
        return AGE_ESTATE;
    process_id = age_process_id(owner_module);
    if (!process_id)
        return AGE_ENOSPC;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < core->config.max_threads; ++index) {
        if (!core->threads[index].in_use) {
            free_slot = &core->threads[index];
            free_index = index;
            break;
        }
    }
    if (!free_slot) {
        age_unlock(&core->process_lock);
        return AGE_ENOSPC;
    }
    free_slot->generation = age_process_next_generation(
        free_slot->generation);
    free_slot->id = age_thread_id(free_slot->generation, free_index);
    free_slot->process_id = process_id;
    free_slot->owner_module = owner_module;
    free_slot->state = AGE_THREAD_RUNNABLE;
    free_slot->priority = priority;
    free_slot->entry = entry;
    free_slot->user_context = user_context;
    free_slot->enqueue_sequence = age_thread_enqueue_locked(core);
    free_slot->requested_action = AGE_THREAD_ACTION_NONE;
    free_slot->requested_status = AGE_OK;
    free_slot->last_status = AGE_OK;
    free_slot->in_use = true;
    *thread_out = free_slot->id;
    age_unlock(&core->process_lock);
    return AGE_OK;
}

age_status_t age_thread_get_info(
    struct age_core *core,
    age_module_id_t owner_module,
    age_thread_id_t thread_id,
    struct age_thread_info *info_out)
{
    struct age_thread_slot *thread;
    age_status_t status;

    if (!core || !owner_module || !thread_id || !info_out)
        return AGE_EINVAL;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    thread = age_thread_find_locked(core, thread_id, owner_module);
    if (!thread) {
        status = AGE_ENOENT;
    } else {
        age_memset(info_out, 0, sizeof(*info_out));
        info_out->thread_id = thread->id;
        info_out->process_id = thread->process_id;
        info_out->owner_module = thread->owner_module;
        info_out->state = thread->state;
        info_out->priority = thread->priority;
        info_out->entry = thread->entry;
        info_out->user_context = thread->user_context;
        info_out->run_count = thread->run_count;
        info_out->wake_deadline_ns = thread->wake_deadline_ns;
        info_out->wait_key = thread->wait_key;
        info_out->last_status = thread->last_status;
        status = AGE_OK;
    }
    age_unlock(&core->process_lock);
    return status;
}

age_status_t age_thread_yield(struct age_core *core,
                                  age_module_id_t owner_module,
                                  age_thread_id_t thread_id)
{
    age_status_t status;

    if (!core || !owner_module || !thread_id)
        return AGE_EINVAL;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    status = age_thread_request_locked(core, owner_module, thread_id,
                                         AGE_THREAD_ACTION_YIELD, NULL);
    age_unlock(&core->process_lock);
    return status;
}

age_status_t age_thread_sleep(struct age_core *core,
                                  age_module_id_t owner_module,
                                  age_thread_id_t thread_id,
                                  uint64_t delay_ns)
{
    struct age_thread_slot *thread;
    uint64_t now;
    age_status_t status;

    if (!core || !owner_module || !thread_id)
        return AGE_EINVAL;
    if (!delay_ns)
        return age_thread_yield(core, owner_module, thread_id);
    now = age_now(core);
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    status = age_thread_request_locked(core, owner_module, thread_id,
                                         AGE_THREAD_ACTION_SLEEP,
                                         &thread);
    if (status == AGE_OK) {
        thread->wake_deadline_ns = delay_ns > UINT64_MAX - now
                                       ? UINT64_MAX
                                       : now + delay_ns;
        status = AGE_EPENDING;
    }
    age_unlock(&core->process_lock);
    return status;
}

age_status_t age_thread_park(struct age_core *core,
                                 age_module_id_t owner_module,
                                 age_thread_id_t thread_id,
                                 uint64_t wait_key)
{
    struct age_thread_slot *thread;
    age_status_t status;

    if (!core || !owner_module || !thread_id || !wait_key)
        return AGE_EINVAL;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    status = age_thread_request_locked(core, owner_module, thread_id,
                                         AGE_THREAD_ACTION_WAIT,
                                         &thread);
    if (status == AGE_OK) {
        thread->wait_key = wait_key;
        status = AGE_EPENDING;
    }
    age_unlock(&core->process_lock);
    return status;
}

static struct age_thread_slot *age_thread_waiter_select_locked(
    struct age_core *core,
    age_module_id_t owner_module,
    uint64_t wait_key)
{
    struct age_thread_slot *best = NULL;
    uint32_t index;

    for (index = 0; index < core->config.max_threads; ++index) {
        struct age_thread_slot *thread = &core->threads[index];
        bool pending = thread->state == AGE_THREAD_RUNNING &&
                       thread->requested_action == AGE_THREAD_ACTION_WAIT;

        if (!thread->in_use || thread->owner_module != owner_module ||
            thread->wait_key != wait_key ||
            (thread->state != AGE_THREAD_BLOCKED && !pending))
            continue;
        if (!best || thread->priority > best->priority ||
            (thread->priority == best->priority &&
             thread->enqueue_sequence < best->enqueue_sequence))
            best = thread;
    }
    return best;
}

age_status_t age_thread_unpark(struct age_core *core,
                                   age_module_id_t owner_module,
                                   uint64_t wait_key,
                                   uint32_t count,
                                   uint32_t *woken_out)
{
    uint32_t woken = 0;
    age_status_t status;

    if (!core || !owner_module || !wait_key || !count || !woken_out)
        return AGE_EINVAL;
    *woken_out = 0;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    while (woken < count) {
        struct age_thread_slot *thread =
            age_thread_waiter_select_locked(core, owner_module, wait_key);

        if (!thread)
            break;
        if (thread->state == AGE_THREAD_RUNNING) {
            thread->requested_action = AGE_THREAD_ACTION_YIELD;
            thread->wait_key = 0;
        } else {
            age_thread_make_runnable_locked(core, thread);
        }
        ++woken;
    }
    *woken_out = woken;
    age_unlock(&core->process_lock);
    return AGE_OK;
}

age_status_t age_thread_exit(struct age_core *core,
                                 age_module_id_t owner_module,
                                 age_thread_id_t thread_id,
                                 age_status_t exit_status)
{
    struct age_thread_slot *thread;
    age_status_t status;

    if (!core || !owner_module || !thread_id)
        return AGE_EINVAL;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    status = age_thread_request_locked(core, owner_module, thread_id,
                                         AGE_THREAD_ACTION_EXIT,
                                         &thread);
    if (status == AGE_OK)
        thread->requested_status = exit_status;
    age_unlock(&core->process_lock);
    return status;
}

age_status_t age_process_handle_close(struct age_core *core,
                                          age_module_id_t owner_module,
                                          uint64_t handle)
{
    struct age_thread_slot *thread;
    age_status_t status;

    if (!core || !owner_module || !handle)
        return AGE_EINVAL;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    thread = age_thread_find_locked(core, handle, owner_module);
    if (!thread) {
        status = AGE_ENOENT;
    } else if (thread->state != AGE_THREAD_STOPPED) {
        status = AGE_EBUSY;
    } else {
        age_thread_clear(thread);
        status = AGE_OK;
    }
    age_unlock(&core->process_lock);
    return status;
}

age_status_t age_process_release_owner(struct age_core *core,
                                           age_module_id_t owner_module)
{
    uint32_t index;
    age_status_t status;

    if (!core || !owner_module)
        return AGE_EINVAL;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    if (core->process_scheduler.current_thread) {
        struct age_thread_slot *current = age_thread_find_locked(
            core, core->process_scheduler.current_thread, owner_module);

        if (current) {
            age_unlock(&core->process_lock);
            return AGE_EBUSY;
        }
    }
    for (index = 0; index < core->config.max_threads; ++index) {
        if (core->threads[index].in_use &&
            core->threads[index].owner_module == owner_module)
            age_thread_clear(&core->threads[index]);
    }
    age_unlock(&core->process_lock);
    return AGE_OK;
}

bool age_process_owner_busy(struct age_core *core,
                              age_module_id_t owner_module)
{
    uint32_t index;
    bool busy = false;

    if (!core || !owner_module)
        return false;
    if (age_lock(core, &core->process_lock) != AGE_OK)
        return true;
    for (index = 0; index < core->config.max_threads; ++index) {
        if (core->threads[index].in_use &&
            core->threads[index].owner_module == owner_module) {
            busy = true;
            break;
        }
    }
    age_unlock(&core->process_lock);
    return busy;
}

static void age_thread_wake_sleepers_locked(struct age_core *core,
                                              uint64_t now_ns)
{
    uint32_t index;

    for (index = 0; index < core->config.max_threads; ++index) {
        struct age_thread_slot *thread = &core->threads[index];

        if (thread->in_use && thread->state == AGE_THREAD_SLEEPING &&
            now_ns >= thread->wake_deadline_ns)
            age_thread_make_runnable_locked(core, thread);
    }
}

static struct age_thread_slot *age_thread_select_locked(
    struct age_core *core)
{
    struct age_thread_slot *best = NULL;
    uint32_t index;

    for (index = 0; index < core->config.max_threads; ++index) {
        struct age_thread_slot *thread = &core->threads[index];

        if (!thread->in_use || thread->state != AGE_THREAD_RUNNABLE)
            continue;
        if (!best || thread->priority > best->priority ||
            (thread->priority == best->priority &&
             thread->enqueue_sequence < best->enqueue_sequence))
            best = thread;
    }
    return best;
}

age_status_t age_thread_dispatch(struct age_core *core,
                                     uint64_t now_ns)
{
    struct age_thread_slot *thread;
    struct age_module_slot *module;
    age_thread_id_t thread_id;
    age_module_id_t owner_module;
    uintptr_t entry;
    uintptr_t user_context;
    uint64_t run_count;
    age_status_t invoke_status;
    age_status_t status;

    if (!core)
        return AGE_EINVAL;
    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    if (core->process_scheduler.current_thread) {
        age_unlock(&core->process_lock);
        return AGE_EBUSY;
    }
    age_thread_wake_sleepers_locked(core, now_ns);
    thread = age_thread_select_locked(core);
    if (!thread) {
        age_unlock(&core->process_lock);
        return AGE_ENOENT;
    }
    module = age_find_module(core, thread->owner_module);
    if (!module || module->state != AGE_MODULE_ACTIVE) {
        thread->state = AGE_THREAD_STOPPED;
        thread->last_status = module ? AGE_ESTATE : AGE_ESTALE;
        age_unlock(&core->process_lock);
        return thread->last_status;
    }
    thread->state = AGE_THREAD_RUNNING;
    thread->requested_action = AGE_THREAD_ACTION_NONE;
    thread->requested_status = AGE_OK;
    thread->wait_key = 0;
    ++thread->run_count;
    core->process_scheduler.current_thread = thread->id;
    thread_id = thread->id;
    owner_module = thread->owner_module;
    entry = thread->entry;
    user_context = thread->user_context;
    run_count = thread->run_count;
    age_unlock(&core->process_lock);

    if (owner_module != AGE_NUCLEUS_MODULE_ID &&
        (core->host.capabilities & AGE_HOST_CAP_GUARDED_EXECUTION) &&
        core->host.invoke_module) {
        const uint64_t arguments[3] = {
            thread_id,
            (uint64_t)user_context,
            run_count,
        };

        invoke_status = core->host.invoke_module(
            core->host.context, owner_module, entry, arguments, 3U);
    } else {
        age_thread_entry_fn function = (age_thread_entry_fn)entry;

        invoke_status = function(thread_id, user_context, run_count);
    }

    status = age_lock(core, &core->process_lock);
    if (status != AGE_OK)
        return status;
    thread = age_thread_find_locked(core, thread_id, owner_module);
    core->process_scheduler.current_thread = 0;
    if (!thread) {
        age_unlock(&core->process_lock);
        return AGE_ESTALE;
    }
    thread->last_status = invoke_status;
    if (invoke_status != AGE_OK &&
        !(invoke_status == AGE_EPENDING &&
          thread->requested_action != AGE_THREAD_ACTION_NONE)) {
        thread->state = AGE_THREAD_STOPPED;
    } else {
        switch (thread->requested_action) {
        case AGE_THREAD_ACTION_SLEEP:
            thread->state = AGE_THREAD_SLEEPING;
            break;
        case AGE_THREAD_ACTION_WAIT:
            thread->state = AGE_THREAD_BLOCKED;
            break;
        case AGE_THREAD_ACTION_EXIT:
            thread->state = AGE_THREAD_STOPPED;
            thread->last_status = thread->requested_status;
            break;
        case AGE_THREAD_ACTION_NONE:
        case AGE_THREAD_ACTION_YIELD:
        default:
            age_thread_make_runnable_locked(core, thread);
            break;
        }
    }
    thread->requested_action = AGE_THREAD_ACTION_NONE;
    thread->requested_status = AGE_OK;
    if (thread->state == AGE_THREAD_STOPPED)
        thread->wait_key = 0;
    status = thread->last_status;
    age_unlock(&core->process_lock);
    return status;
}
