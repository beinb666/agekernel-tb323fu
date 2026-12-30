#ifndef AGE_XOX_LOADER_H
#define AGE_XOX_LOADER_H

#include "age/core.h"
#include "age/xox_image.h"

#define AGE_XOX_EXECUTOR_ABI_VERSION AGE_ABI_VERSION
#define AGE_XOX_DEFAULT_UPDATE_STATE_SIZE (1024U * 1024U)
#define AGE_XOX_MAX_IMAGE_SIZE (32U * 1024U * 1024U)

struct age_xox_loader;

struct age_xox_mapping {
    void *handle;
};

struct age_xox_executor_ops {
    uint32_t abi_version;
    uint32_t struct_size;
    void *context;

    age_status_t (*map)(void *context,
                          const struct age_xox_image_view *image,
                          struct age_xox_mapping *mapping_out);
    age_status_t (*link)(
        void *context,
        struct age_xox_mapping *mapping,
        const struct age_xox_image_view *image,
        const struct age_xox_runtime *runtime,
        age_module_id_t module_id);
    void (*unmap)(void *context, struct age_xox_mapping *mapping);
    age_status_t (*invoke)(
        void *context,
        const struct age_xox_mapping *mapping,
        const struct age_xox_runtime *runtime,
        age_module_id_t module_id,
        uint32_t event,
        const void *payload,
        size_t payload_size);
    age_status_t (*resolve_patch)(
        void *context,
        const struct age_xox_mapping *mapping,
        uint64_t function_offset,
        uint64_t context_offset,
        age_patch_fn *implementation_out,
        void **implementation_context_out);
    age_status_t (*module_memory_alloc)(void *context,
                                          age_module_id_t module_id,
                                          size_t size,
                                          size_t alignment,
                                          void **address_out);
    age_status_t (*module_memory_free)(void *context,
                                         age_module_id_t module_id,
                                         void *address,
                                         size_t size);
    age_status_t (*module_memory_release)(void *context,
                                            age_module_id_t module_id);
};

struct age_xox_loader_config {
    uint32_t struct_size;
    uint32_t max_modules;
    size_t max_update_state_size;
    struct age_xox_executor_ops executor;
};

void age_xox_loader_default_config(
    struct age_xox_loader_config *config);

age_status_t age_xox_loader_create(
    struct age_core *core,
    const struct age_xox_loader_config *config,
    struct age_xox_loader **loader_out);
age_status_t age_xox_loader_destroy(struct age_xox_loader *loader);

age_status_t age_xox_loader_load(
    struct age_xox_loader *loader,
    const void *blob,
    size_t blob_size,
    age_module_id_t *module_id_out);
age_status_t age_xox_loader_unload(
    struct age_xox_loader *loader,
    age_module_id_t module_id);
age_status_t age_xox_loader_update(
    struct age_xox_loader *loader,
    age_module_id_t module_id,
    const void *blob,
    size_t blob_size,
    age_module_id_t *new_module_id_out);
uint32_t age_xox_loader_module_count(struct age_xox_loader *loader);
age_status_t age_xox_loader_list(
    struct age_xox_loader *loader,
    struct age_xox_module_info *entries,
    uint32_t capacity,
    uint32_t *count_out,
    uint32_t *total_out);
/* Drives AGE_XOX_TICK for every active module. A module's watchdog can only be
 * refreshed from inside a module entry point, so without this periodic call a
 * module that declares a watchdog timeout will always be reaped after START. */
age_status_t age_xox_loader_tick(struct age_xox_loader *loader);

#endif
