#include "age/resident.h"

static struct age_api *age_resident_api(void *context)
{
    struct age_resident *resident = context;

    return resident ? resident->api : NULL;
}

age_status_t age_resident_api_snapshot_begin(
    void *context, age_module_id_t owner,
    age_object_handle_t *snapshot_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_snapshot_begin(api, owner, snapshot_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_snapshot_end(
    void *context, age_module_id_t owner, age_object_handle_t snapshot)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_snapshot_end(api, owner, snapshot) : AGE_ESTATE;
}

age_status_t age_resident_api_task_open(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    const struct age_task_selector *selector,
    age_object_handle_t *task_out, struct age_task_info *info_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_task_open(api, owner, snapshot, selector, task_out,
                                     info_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_task_read(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    void *buffer, size_t size)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_task_read(api, owner, snapshot, task,
                                     virtual_address, buffer, size)
               : AGE_ESTATE;
}

age_status_t age_resident_api_task_write(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    const void *buffer, size_t size)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_task_write(api, owner, snapshot, task,
                                      virtual_address, buffer, size)
               : AGE_ESTATE;
}

age_status_t age_resident_api_memory_regions(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t task, age_object_handle_t *cursor,
    struct age_memory_region *regions, uint32_t capacity,
    uint32_t *count_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_memory_regions(api, owner, snapshot, task, cursor,
                                          regions, capacity, count_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_module_find(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    const char *name, age_object_handle_t *module_out,
    struct age_module_info *info_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_module_find(api, owner, snapshot, name, module_out,
                                       info_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_module_iterate(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t *cursor, struct age_module_info *modules,
    uint32_t capacity, uint32_t *count_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_module_iterate(api, owner, snapshot, cursor,
                                          modules, capacity, count_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_vaddr_to_paddr(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    struct age_page_mapping *mapping_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_vaddr_to_paddr(api, owner, snapshot, task,
                                          virtual_address, mapping_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_memory_watch(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    const struct age_memory_watch_request *request,
    age_object_handle_t *watch_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_memory_watch(api, owner, snapshot, request,
                                        watch_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_event_subscribe(
    void *context, age_module_id_t owner,
    const struct age_event_subscription_request *request,
    age_object_handle_t *subscription_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_event_subscribe(api, owner, request,
                                           subscription_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_event_poll(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t subscription, struct age_event *events,
    uint32_t capacity, uint32_t *count_out, uint64_t *dropped_out)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_event_poll(api, owner, snapshot, subscription,
                                      events, capacity, count_out, dropped_out)
               : AGE_ESTATE;
}

age_status_t age_resident_api_handle_close(
    void *context, age_module_id_t owner, age_object_handle_t handle)
{
    struct age_api *api = age_resident_api(context);

    return api ? age_api_handle_close(api, owner, handle) : AGE_ESTATE;
}

void age_resident_api_release_owner(void *context,
                                      age_module_id_t owner)
{
    struct age_api *api = age_resident_api(context);

    if (api)
        age_api_release_owner(api, owner);
}
