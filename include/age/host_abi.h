#ifndef AGE_HOST_ABI_H
#define AGE_HOST_ABI_H

#include "age/types.h"
#include "age/agent_abi.h"
#include "age/arm64_pt.h"
#include "age/kernel_profile.h"
#include "age/api.h"

#define AGE_HOST_ABI_VERSION AGE_ABI_VERSION

enum age_persist_record {
    AGE_PERSIST_BOOT_LEDGER = 1,
    AGE_PERSIST_CRASH_CAPSULE = 2,
};

enum age_log_level {
    AGE_LOG_ERROR = 0,
    AGE_LOG_WARNING = 1,
    AGE_LOG_INFORMATION = 2,
    AGE_LOG_DEBUG = 3,
};

enum age_host_capability {
    AGE_HOST_CAP_PERSISTENCE = 1ULL << 0,
    AGE_HOST_CAP_REBOOT = 1ULL << 1,
    AGE_HOST_CAP_EXECUTION_SLOTS = 1ULL << 2,
    AGE_HOST_CAP_XOX_VERIFY = 1ULL << 3,
    AGE_HOST_CAP_ASYNC_NOTIFY = 1ULL << 4,
    AGE_HOST_CAP_GUARDED_EXECUTION = 1ULL << 5,
    AGE_HOST_CAP_PHYSICAL_MEMORY = 1ULL << 6,
    AGE_HOST_CAP_PAGE_TABLE_WALK = 1ULL << 7,
    AGE_HOST_CAP_KERNEL_PROFILE = 1ULL << 8,
    AGE_HOST_CAP_AGE_API = 1ULL << 9,
    AGE_HOST_CAP_LSM_STATIC = 1ULL << 16,
    AGE_HOST_CAP_FTRACE = 1ULL << 17,
    AGE_HOST_CAP_KPROBE = 1ULL << 18,
    AGE_HOST_CAP_TRACEPOINT = 1ULL << 19,
    AGE_HOST_CAP_NETFILTER = 1ULL << 20,
    AGE_HOST_CAP_TEXT_PATCH = 1ULL << 21,
};

/** Host functions supplied by the platform proxy. */
struct age_host_ops {
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t capabilities;
    void *context;

    void *(*alloc)(void *context, size_t size, size_t alignment);
    void (*free)(void *context, void *address, size_t size);
    uint64_t (*time_ns)(void *context);
    uint32_t (*execution_slot)(void *context);
    void (*relax)(void *context);

    age_status_t (*persist_read)(void *context, uint32_t record,
                                   void *buffer, size_t size);
    age_status_t (*persist_write)(void *context, uint32_t record,
                                    const void *buffer, size_t size);
    age_status_t (*verify_xox_image)(
        void *context,
        const void *signed_data,
        size_t signed_size,
        const void *signature,
        size_t signature_size,
        const struct age_identity *identity);
    void (*emergency_reboot)(void *context, uint32_t reason);
    void (*log)(void *context, uint32_t level, const char *message);
    void (*async_notify)(void *context);
    age_status_t (*invoke_module)(void *context,
                                    age_module_id_t module_id,
                                    uintptr_t function,
                                    const uint64_t *arguments,
                                    uint32_t argument_count);
    age_status_t (*agent_resolve)(
        void *context,
        const struct age_agent_command *command,
        struct age_agent_response *response);
    age_status_t (*phys_read)(void *context,
                                uint64_t physical,
                                void *buffer,
                                size_t size);
    age_status_t (*phys_write)(void *context,
                                 uint64_t physical,
                                 const void *buffer,
                                 size_t size);
    age_status_t (*translate)(
        void *context,
        const struct age_arm64_pt_config *config,
        uint64_t root_physical,
        uint64_t virtual_address,
        struct age_arm64_translation *translation);
    age_status_t (*kernel_profile_install)(
        void *context,
        const struct age_kernel_profile *profile);
    age_status_t (*process_root)(void *context,
                                   uint32_t pid,
                                   uint64_t process_start_time,
                                   uint64_t *root_physical_out);
    age_status_t (*api_snapshot_begin)(
        void *context, age_module_id_t owner,
        age_object_handle_t *snapshot_out);
    age_status_t (*api_snapshot_end)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot);
    age_status_t (*api_task_open)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot,
        const struct age_task_selector *selector,
        age_object_handle_t *task_out,
        struct age_task_info *info_out);
    age_status_t (*api_task_read)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot, age_object_handle_t task,
        uint64_t virtual_address, void *buffer, size_t size);
    age_status_t (*api_task_write)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot, age_object_handle_t task,
        uint64_t virtual_address, const void *buffer, size_t size);
    age_status_t (*api_memory_regions)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot, age_object_handle_t task,
        age_object_handle_t *cursor,
        struct age_memory_region *regions, uint32_t capacity,
        uint32_t *count_out);
    age_status_t (*api_module_find)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot, const char *name,
        age_object_handle_t *module_out,
        struct age_module_info *info_out);
    age_status_t (*api_module_iterate)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot, age_object_handle_t *cursor,
        struct age_module_info *modules, uint32_t capacity,
        uint32_t *count_out);
    age_status_t (*api_vaddr_to_paddr)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot, age_object_handle_t task,
        uint64_t virtual_address, struct age_page_mapping *mapping_out);
    age_status_t (*api_memory_watch)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot,
        const struct age_memory_watch_request *request,
        age_object_handle_t *watch_out);
    age_status_t (*api_event_subscribe)(
        void *context, age_module_id_t owner,
        const struct age_event_subscription_request *request,
        age_object_handle_t *subscription_out);
    age_status_t (*api_event_poll)(
        void *context, age_module_id_t owner,
        age_object_handle_t snapshot,
        age_object_handle_t subscription, struct age_event *events,
        uint32_t capacity, uint32_t *count_out, uint64_t *dropped_out);
    age_status_t (*api_handle_close)(
        void *context, age_module_id_t owner,
        age_object_handle_t handle);
    void (*api_release_owner)(void *context, age_module_id_t owner);
};

#endif
