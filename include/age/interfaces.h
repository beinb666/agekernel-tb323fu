#ifndef AGE_INTERFACES_H
#define AGE_INTERFACES_H

#include "age/api.h"
#include "age/arm64_pt.h"
#include "age/async.h"
#include "age/kernel_profile.h"
#include "age/process.h"

#define AGE_MEMORY_INTERFACE_VERSION (1U << 16)
#define AGE_SCHEDULER_INTERFACE_VERSION (1U << 16)

#define AGE_MEMORY_INTERFACE_UUID_INIT                                  \
    {{0xe1U, 0xd4U, 0xa6U, 0xb0U, 0x5cU, 0x1aU, 0x4cU, 0x02U,          \
      0x8dU, 0x91U, 0x35U, 0xbaU, 0x95U, 0xdeU, 0x6aU, 0x10U}}

#define AGE_SCHEDULER_INTERFACE_UUID_INIT                               \
    {{0x4fU, 0xf8U, 0x2cU, 0xc1U, 0x7eU, 0x3bU, 0x47U, 0x6eU,          \
      0xb1U, 0xa9U, 0xf2U, 0x28U, 0x67U, 0x85U, 0x31U, 0x42U}}

struct age_memory_ops_v1 {
    uint32_t abi_version;
    uint32_t struct_size;
    age_status_t (*phys_read)(void *context, uint64_t physical,
                                void *buffer, size_t size);
    age_status_t (*phys_write)(void *context, uint64_t physical,
                                 const void *buffer, size_t size);
    age_status_t (*translate)(
        void *context, const struct age_arm64_pt_config *config,
        uint64_t root_physical, uint64_t virtual_address,
        struct age_arm64_translation *translation);
    age_status_t (*kernel_profile_install)(
        void *context, const struct age_kernel_profile *profile);
    age_status_t (*process_root)(void *context, uint32_t pid,
                                   uint64_t process_start_time,
                                   uint64_t *root_physical_out);
    age_status_t (*snapshot_begin)(void *context,
                                     age_object_handle_t *snapshot_out);
    age_status_t (*snapshot_end)(void *context,
                                   age_object_handle_t snapshot);
    age_status_t (*task_open)(
        void *context, age_object_handle_t snapshot,
        const struct age_task_selector *selector,
        age_object_handle_t *task_out, struct age_task_info *info_out);
    age_status_t (*task_read)(
        void *context, age_object_handle_t snapshot,
        age_object_handle_t task, uint64_t virtual_address,
        void *buffer, size_t size);
    age_status_t (*task_write)(
        void *context, age_object_handle_t snapshot,
        age_object_handle_t task, uint64_t virtual_address,
        const void *buffer, size_t size);
    age_status_t (*memory_regions)(
        void *context, age_object_handle_t snapshot,
        age_object_handle_t task, age_object_handle_t *cursor,
        struct age_memory_region *regions, uint32_t capacity,
        uint32_t *count_out);
    age_status_t (*module_find)(
        void *context, age_object_handle_t snapshot, const char *name,
        age_object_handle_t *module_out,
        struct age_module_info *info_out);
    age_status_t (*module_iterate)(
        void *context, age_object_handle_t snapshot,
        age_object_handle_t *cursor, struct age_module_info *modules,
        uint32_t capacity, uint32_t *count_out);
    age_status_t (*vaddr_to_paddr)(
        void *context, age_object_handle_t snapshot,
        age_object_handle_t task, uint64_t virtual_address,
        struct age_page_mapping *mapping_out);
    age_status_t (*memory_watch)(
        void *context, age_object_handle_t snapshot,
        const struct age_memory_watch_request *request,
        age_object_handle_t *watch_out);
    age_status_t (*event_subscribe)(
        void *context,
        const struct age_event_subscription_request *request,
        age_object_handle_t *subscription_out);
    age_status_t (*event_poll)(
        void *context, age_object_handle_t snapshot,
        age_object_handle_t subscription, struct age_event *events,
        uint32_t capacity, uint32_t *count_out, uint64_t *dropped_out);
    age_status_t (*handle_close)(void *context,
                                   age_object_handle_t handle);
};

struct age_scheduler_ops_v1 {
    uint32_t abi_version;
    uint32_t struct_size;
    age_status_t (*async_submit)(
        void *context, const struct age_service_ref *service,
        uint32_t method_id, const void *request, size_t request_size,
        size_t response_capacity, age_async_ticket_t *ticket_out);
    age_status_t (*async_submit_priority)(
        void *context, const struct age_service_ref *service,
        uint32_t method_id, uint32_t priority, const void *request,
        size_t request_size, size_t response_capacity,
        age_async_ticket_t *ticket_out);
    age_status_t (*async_take)(
        void *context, age_module_id_t consumer_module,
        age_async_ticket_t ticket, void *response, size_t *response_size,
        age_status_t *call_status_out);
};

_Static_assert(sizeof(struct age_memory_ops_v1) == 152U,
               "Arrogance memory interface ABI changed");
_Static_assert(sizeof(struct age_scheduler_ops_v1) == 32U,
               "Arrogance scheduler interface ABI changed");

#endif
