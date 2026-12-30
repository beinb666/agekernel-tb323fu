#ifndef AGE_API_H
#define AGE_API_H

#include "age/model.h"

#define AGE_API_ABI_VERSION age_version(1, 0)
#define AGE_API_DEFAULT_MAX_WATCH_SIZE (1024U * 1024U)

enum age_event_type {
    AGE_EVENT_MEMORY_CHANGED = 1,
    AGE_EVENT_MEMORY_UNAVAILABLE,
    AGE_EVENT_MEMORY_RECOVERED,
};

enum age_event_mask {
    AGE_EVENT_MASK_MEMORY_CHANGED = 1ULL << 0,
    AGE_EVENT_MASK_MEMORY_UNAVAILABLE = 1ULL << 1,
    AGE_EVENT_MASK_MEMORY_RECOVERED = 1ULL << 2,
    AGE_EVENT_MASK_ALL = (1ULL << 3) - 1U,
};

struct age_api_config {
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t max_model_objects;
    uint32_t max_resources;
    uint32_t event_capacity;
    uint32_t max_watch_size;
};

struct age_api;

struct age_memory_watch_request {
    uint32_t abi_version;
    uint32_t struct_size;
    age_object_handle_t task;
    uint64_t virtual_address;
    uint64_t size;
    uint32_t flags;
    uint32_t reserved;
};

struct age_event_subscription_request {
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t event_mask;
};

struct age_event {
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t sequence;
    uint32_t type;
    uint32_t flags;
    age_object_handle_t watch;
    age_object_handle_t task;
    uint64_t virtual_address;
    uint64_t size;
    uint64_t previous_hash;
    uint64_t current_hash;
    uint64_t trace_epoch;
    age_status_t status;
    uint32_t reserved;
};

void age_api_default_config(struct age_api_config *config);
age_status_t age_api_create(
    struct age_trace *trace,
    const struct age_model_allocator *allocator,
    const struct age_api_config *config,
    struct age_api **api_out);
void age_api_destroy(struct age_api *api);

age_status_t age_api_snapshot_begin(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t *snapshot_out);
age_status_t age_api_snapshot_end(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot);

age_status_t age_api_task_open(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    const struct age_task_selector *selector,
    age_object_handle_t *task_out,
    struct age_task_info *info_out);
age_status_t age_api_task_read(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    void *buffer,
    size_t size);
age_status_t age_api_task_write(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    const void *buffer,
    size_t size);
age_status_t age_api_memory_regions(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t task,
    age_object_handle_t *cursor,
    struct age_memory_region *regions,
    uint32_t capacity,
    uint32_t *count_out);
age_status_t age_api_module_find(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    const char *name,
    age_object_handle_t *module_out,
    struct age_module_info *info_out);
age_status_t age_api_module_iterate(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t *cursor,
    struct age_module_info *modules,
    uint32_t capacity,
    uint32_t *count_out);
age_status_t age_api_vaddr_to_paddr(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    struct age_page_mapping *mapping_out);

age_status_t age_api_memory_watch(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    const struct age_memory_watch_request *request,
    age_object_handle_t *watch_out);
age_status_t age_api_event_subscribe(
    struct age_api *api,
    age_module_id_t owner,
    const struct age_event_subscription_request *request,
    age_object_handle_t *subscription_out);
age_status_t age_api_event_poll(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t snapshot,
    age_object_handle_t subscription,
    struct age_event *events,
    uint32_t capacity,
    uint32_t *count_out,
    uint64_t *dropped_out);

age_status_t age_api_handle_close(
    struct age_api *api,
    age_module_id_t owner,
    age_object_handle_t handle);
void age_api_release_owner(struct age_api *api, age_module_id_t owner);

#endif
