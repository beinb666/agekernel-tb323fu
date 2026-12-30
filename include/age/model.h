#ifndef AGE_MODEL_H
#define AGE_MODEL_H

#include "age/task.h"

#define AGE_MODEL_ABI_VERSION age_version(1, 0)
#define AGE_MODEL_COMM_SIZE 32U
#define AGE_MODEL_MODULE_NAME_SIZE 128U
#define AGE_MODEL_MAX_MAPLE_DEPTH 32U

typedef uint64_t age_object_handle_t;

#define AGE_OBJECT_HANDLE_INVALID ((age_object_handle_t)0)

enum age_model_object_type {
    AGE_MODEL_OBJECT_TASK = 1,
    AGE_MODEL_OBJECT_MM,
    AGE_MODEL_OBJECT_VMA,
    AGE_MODEL_OBJECT_REGION_CURSOR,
    AGE_MODEL_OBJECT_MODULE,
    AGE_MODEL_OBJECT_MODULE_CURSOR,
};

struct age_model_allocator {
    void *context;
    void *(*alloc)(void *context, size_t size, size_t alignment);
    void (*free)(void *context, void *address, size_t size);
};

struct age_model_config {
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t max_objects;
    uint32_t max_module_walk;
};

struct age_model;

struct age_file_identity {
    uint32_t valid;
    uint32_t reserved;
    uint64_t device;
    uint64_t inode;
    uint64_t generation;
};

struct age_task_info {
    uint32_t abi_version;
    uint32_t struct_size;
    age_object_handle_t task;
    uint32_t pid;
    uint32_t tgid;
    uint64_t start_boottime;
    char comm[AGE_MODEL_COMM_SIZE];
};

struct age_mm_info {
    uint32_t abi_version;
    uint32_t struct_size;
    age_object_handle_t mm;
    age_object_handle_t task;
    uint64_t trace_epoch;
};

struct age_memory_region {
    age_object_handle_t vma;
    uint64_t start;
    uint64_t end;
    uint64_t flags;
    struct age_file_identity file;
};

struct age_module_info {
    age_object_handle_t module;
    uint32_t state;
    uint32_t reserved;
    uint64_t text_base;
    uint64_t text_size;
    uint64_t data_base;
    uint64_t data_size;
    char name[AGE_MODEL_MODULE_NAME_SIZE];
};

struct age_page_mapping {
    uint64_t virtual_address;
    uint64_t physical_address;
    uint64_t page_size;
    uint64_t descriptor;
    uint32_t level;
    uint32_t access;
};

void age_model_default_config(struct age_model_config *config);
age_status_t age_model_create(
    struct age_trace *trace,
    const struct age_model_allocator *allocator,
    const struct age_model_config *config,
    struct age_model **model_out);
void age_model_destroy(struct age_model *model);

age_status_t age_model_task_open(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    const struct age_task_selector *selector,
    age_object_handle_t *task_out,
    struct age_task_info *info_out);
age_status_t age_model_task_info(
    struct age_model *model,
    age_module_id_t owner,
    age_object_handle_t task,
    struct age_task_info *info_out);
age_status_t age_model_mm_open(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    age_object_handle_t task,
    age_object_handle_t *mm_out,
    struct age_mm_info *info_out);
age_status_t age_model_task_read(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    void *buffer,
    size_t size);
age_status_t age_model_task_write(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    const void *buffer,
    size_t size);
age_status_t age_model_vaddr_to_paddr(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    age_object_handle_t task,
    uint64_t virtual_address,
    struct age_page_mapping *mapping_out);

age_status_t age_model_regions_begin(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    age_object_handle_t mm,
    age_object_handle_t *cursor_out);
age_status_t age_model_regions_next(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    age_object_handle_t cursor,
    struct age_memory_region *regions,
    uint32_t capacity,
    uint32_t *count_out);

age_status_t age_model_modules_begin(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    age_object_handle_t *cursor_out);
age_status_t age_model_modules_next(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    age_object_handle_t cursor,
    struct age_module_info *modules,
    uint32_t capacity,
    uint32_t *count_out);
age_status_t age_model_module_find(
    struct age_model *model,
    age_module_id_t owner,
    const struct age_trace_snapshot *snapshot,
    const char *name,
    age_object_handle_t *module_out,
    struct age_module_info *info_out);

age_status_t age_model_handle_close(
    struct age_model *model,
    age_module_id_t owner,
    age_object_handle_t handle);
void age_model_release_owner(struct age_model *model,
                                age_module_id_t owner);

#endif
