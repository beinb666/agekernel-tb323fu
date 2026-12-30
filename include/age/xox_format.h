#ifndef AGE_XOX_FORMAT_V4_H
#define AGE_XOX_FORMAT_V4_H

#include "age/async.h"
#include "age/agent_abi.h"
#include "age/arm64_pt.h"
#include "age/kernel_profile.h"
#include "age/api.h"
#include "age/interfaces.h"

#define AGE_XOX_MAGIC 0x34584f58U
#define AGE_XOX_FORMAT_VERSION age_version(4, 1)
#define AGE_XOX_SIGNATURE_MAX 512U
#define AGE_XOX_IMPORT_MAX 64U
#define AGE_XOX_RELOCATION_MAX 512U
#define AGE_XOX_CONTEXT_NONE UINT64_MAX

enum age_xox_architecture {
    AGE_XOX_ARCH_AARCH64 = 1,
};

enum age_xox_image_flag {
    AGE_XOX_IMAGE_PATCH = 1U << 0,
    AGE_XOX_IMAGE_SERVICE_PROVIDER = 1U << 1,
    AGE_XOX_IMAGE_RECOVERY = 1U << 2,
};

enum age_xox_lifecycle_event {
    AGE_XOX_PROBE = 1,
    AGE_XOX_INIT,
    AGE_XOX_START,
    AGE_XOX_QUIESCE,
    AGE_XOX_STOP,
    AGE_XOX_FINI,
    AGE_XOX_UPDATE_EXPORT,
    AGE_XOX_UPDATE_IMPORT,
    /* Periodic liveness tick: the only event a module can use to refresh its
     * watchdog once START has returned. Appended so earlier values keep their
     * numbers on the wire. */
    AGE_XOX_TICK,
};

enum age_xox_manifest_flag {
    AGE_XOX_MANIFEST_STATEFUL_UPDATE = 1U << 0,
};

enum age_xox_section {
    AGE_XOX_SECTION_TEXT = 1,
    AGE_XOX_SECTION_RODATA,
    AGE_XOX_SECTION_DATA,
};

enum age_xox_symbol_kind {
    AGE_XOX_SYMBOL_SECTION = 1,
    AGE_XOX_SYMBOL_IMPORT,
    AGE_XOX_SYMBOL_RUNTIME,
};

enum age_xox_relocation_type {
    AGE_XOX_RELOC_ABS64 = 1,
    AGE_XOX_RELOC_PREL32,
    AGE_XOX_RELOC_CALL26,
    AGE_XOX_RELOC_JUMP26,
    AGE_XOX_RELOC_ADR_PREL_PG_HI21,
    AGE_XOX_RELOC_ADD_ABS_LO12_NC,
    AGE_XOX_RELOC_LDST8_ABS_LO12_NC,
    AGE_XOX_RELOC_LDST16_ABS_LO12_NC,
    AGE_XOX_RELOC_LDST32_ABS_LO12_NC,
    AGE_XOX_RELOC_LDST64_ABS_LO12_NC,
    AGE_XOX_RELOC_LDST128_ABS_LO12_NC,
};

struct age_xox_header {
    uint32_t magic;
    uint32_t header_size;
    uint32_t format_version;
    uint32_t required_abi_version;
    uint32_t architecture;
    uint32_t flags;
    uint64_t image_size;

    uint64_t text_offset;
    uint64_t text_size;
    uint64_t rodata_offset;
    uint64_t rodata_size;
    uint64_t data_offset;
    uint64_t data_size;
    uint64_t bss_size;
    uint64_t entry_offset;

    uint64_t manifest_offset;
    uint64_t manifest_size;
    uint64_t patch_table_offset;
    uint32_t patch_count;
    uint32_t reserved;

    uint64_t import_table_offset;
    uint32_t import_count;
    uint32_t relocation_count;
    uint64_t relocation_table_offset;

    uint64_t signature_offset;
    uint32_t signature_size;
    uint32_t checksum;
};

struct age_xox_manifest {
    struct age_identity identity;
    char name[AGE_NAME_MAX];
    uint64_t capabilities;
    uint64_t watchdog_timeout_ns;
    uint32_t flags;
    uint32_t reserved;
};

struct age_xox_update_export {
    struct age_identity target_identity;
    void *state;
    size_t capacity;
    size_t *size_out;
};

struct age_xox_update_import {
    struct age_identity source_identity;
    const void *state;
    size_t size;
};

struct age_xox_patch_record {
    struct age_uuid service_uuid;
    uint16_t interface_major;
    uint16_t reserved;
    uint32_t method_id;
    uint32_t mode;
    int32_t priority;
    uint64_t function_offset;
    uint64_t context_offset;
};

struct age_xox_import_record {
    struct age_uuid service_uuid;
    uint32_t minimum_version;
    uint32_t flags;
};

struct age_xox_relocation_record {
    uint32_t target_section;
    uint32_t type;
    uint64_t offset;
    int64_t addend;
    uint32_t symbol_kind;
    uint32_t symbol_index;
};

struct age_xox_runtime;
struct age_fault_report;

typedef age_status_t (*age_xox_entry_fn)(
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id,
    uint32_t event,
    const void *payload,
    size_t payload_size);

struct age_xox_runtime {
    uint32_t abi_version;
    uint32_t struct_size;
    void *context;

    age_status_t (*service_publish)(
        void *context,
        age_module_id_t provider_module,
        const struct age_service_descriptor *descriptor,
        const struct age_method_descriptor *methods,
        uint32_t method_count);
    age_status_t (*service_acquire)(
        void *context,
        age_module_id_t consumer_module,
        const struct age_uuid *service_uuid,
        uint32_t minimum_version,
        struct age_service_ref *service_out);
    age_status_t (*service_unpublish)(
        void *context,
        age_module_id_t provider_module,
        const struct age_uuid *service_uuid,
        uint16_t interface_major);
    age_status_t (*service_call)(
        void *context,
        const struct age_service_ref *service,
        uint32_t method_id,
        const void *request,
        size_t request_size,
        void *response,
        size_t *response_size);
    age_status_t (*async_submit)(
        void *context,
        const struct age_service_ref *service,
        uint32_t method_id,
        const void *request,
        size_t request_size,
        size_t response_capacity,
        age_async_ticket_t *ticket_out);
    age_status_t (*async_take)(
        void *context,
        age_module_id_t consumer_module,
        age_async_ticket_t ticket,
        void *response,
        size_t *response_size,
        age_status_t *call_status_out);
    age_status_t (*patch_begin)(
        void *context,
        age_module_id_t patch_module,
        const struct age_patch_manifest *manifest,
        struct age_patch_transaction *transaction);
    age_status_t (*patch_stage)(
        void *context,
        struct age_patch_transaction *transaction,
        const struct age_patch_operation *operation);
    age_status_t (*patch_commit)(
        void *context,
        struct age_patch_transaction *transaction);
    age_status_t (*patch_remove)(void *context,
                                   age_patch_id_t patch_id);
    age_status_t (*heartbeat)(void *context,
                                age_module_id_t module_id);
    age_status_t (*memory_alloc)(void *context,
                                   age_module_id_t module_id,
                                   size_t size,
                                   size_t alignment,
                                   void **address_out);
    age_status_t (*memory_free)(void *context,
                                  age_module_id_t module_id,
                                  void *address,
                                  size_t size);
    void (*panic)(void *context, const struct age_fault_report *fault);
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
    age_status_t (*snapshot_begin)(
        void *context, age_object_handle_t *snapshot_out);
    age_status_t (*snapshot_end)(void *context,
                                   age_object_handle_t snapshot);
    age_status_t (*task_open)(
        void *context, age_object_handle_t snapshot,
        const struct age_task_selector *selector,
        age_object_handle_t *task_out,
        struct age_task_info *info_out);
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
    age_status_t (*async_submit_priority)(
        void *context,
        const struct age_service_ref *service,
        uint32_t method_id,
        uint32_t priority,
        const void *request,
        size_t request_size,
        size_t response_capacity,
        age_async_ticket_t *ticket_out);
    age_status_t (*query_interface)(
        void *context,
        const struct age_uuid *interface_uuid,
        uint32_t minimum_version,
        const void **interface_out);
};

#define AGE_XOX_RUNTIME_V4_10_SIZE 288U
#define AGE_XOX_RUNTIME_V4_11_SIZE 296U

_Static_assert(offsetof(struct age_xox_runtime, query_interface) ==
                   AGE_XOX_RUNTIME_V4_10_SIZE,
               "Arrogance runtime must remain append-only");
_Static_assert(sizeof(struct age_xox_runtime) ==
                   AGE_XOX_RUNTIME_V4_11_SIZE,
               "Arrogance runtime ABI layout changed");

#endif
