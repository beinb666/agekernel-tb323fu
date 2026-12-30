#ifndef AGE_KERNEL_PROFILE_H
#define AGE_KERNEL_PROFILE_H

#include "age/types.h"

#define AGE_KERNEL_PROFILE_MAGIC 0x4b454741U
#define AGE_KERNEL_PROFILE_VERSION age_version(1, 2)
#define AGE_KERNEL_PROFILE_LEGACY_VERSION age_version(1, 1)
#define AGE_KERNEL_BUILD_ID_SIZE 32U

enum age_kernel_profile_flags {
    AGE_KERNEL_PROFILE_HAS_BUILD_ID = 1U << 0,
    AGE_KERNEL_PROFILE_HAS_KERNEL_ROOT = 1U << 1,
    AGE_KERNEL_PROFILE_HAS_INIT_TASK = 1U << 2,
    AGE_KERNEL_PROFILE_HAS_PAGE_OFFSET = 1U << 3,
    AGE_KERNEL_PROFILE_HAS_VMA_MODEL = 1U << 4,
    AGE_KERNEL_PROFILE_HAS_MODULE_MODEL = 1U << 5,
};

struct age_kernel_offsets {
    uint32_t task_tasks;
    uint32_t task_pid;
    uint32_t task_tgid;
    uint32_t task_comm;
    uint32_t task_mm;
    uint32_t task_start_boottime;
    uint32_t mm_pgd;
    uint32_t mm_mt;
    uint32_t mm_arg_start;
    uint32_t mm_arg_end;
    uint32_t mm_mt_root;
    uint32_t vma_vm_start;
    uint32_t vma_vm_end;
    uint32_t vma_vm_flags;
    uint32_t vma_vm_file;
    uint32_t vma_vm_next;
    uint32_t file_f_inode;
    uint32_t inode_i_ino;
    uint32_t inode_i_generation;
    uint32_t inode_i_sb;
    uint32_t super_block_s_dev;
    uint32_t module_list;
    uint32_t module_name;
    uint32_t module_state;
    uint32_t module_text_base;
    uint32_t module_text_size;
    uint32_t module_data_base;
    uint32_t module_data_size;
    uint32_t module_name_size;
    uint32_t module_memory_count;
    uint32_t module_memory_stride;
};

struct age_kernel_profile {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t flags;
    uint8_t build_id[AGE_KERNEL_BUILD_ID_SIZE];
    uint8_t build_id_size;
    uint8_t page_shift;
    uint8_t levels;
    uint8_t va_bits;
    uint8_t pa_bits;
    uint8_t reserved[3];
    uint64_t kernel_root_pa;
    uint64_t init_task_va;
    uint64_t page_offset;
    uint64_t kimage_vaddr;
    uint64_t kimage_voffset;
    uint64_t physical_start;
    uint64_t physical_end;
    uint32_t clock_hz;
    uint32_t reserved_profile;
    struct age_kernel_offsets offsets;
    uint64_t modules_head_va;
};

_Static_assert(sizeof(struct age_kernel_offsets) == 124U,
               "Arrogance kernel offsets ABI changed");
_Static_assert(sizeof(struct age_kernel_profile) == 256U,
               "Arrogance kernel profile ABI changed");

static inline bool age_kernel_profile_build_id_equal(
    const struct age_kernel_profile *profile,
    const uint8_t *build_id,
    size_t build_id_size)
{
    size_t index;

    if (!profile || !build_id || !build_id_size ||
        build_id_size != profile->build_id_size ||
        build_id_size > AGE_KERNEL_BUILD_ID_SIZE)
        return false;
    for (index = 0; index < build_id_size; ++index) {
        if (profile->build_id[index] != build_id[index])
            return false;
    }
    return true;
}

static inline age_status_t age_kernel_profile_validate(
    const struct age_kernel_profile *profile)
{
    uint32_t known_flags = AGE_KERNEL_PROFILE_HAS_BUILD_ID |
                           AGE_KERNEL_PROFILE_HAS_KERNEL_ROOT |
                           AGE_KERNEL_PROFILE_HAS_INIT_TASK |
                           AGE_KERNEL_PROFILE_HAS_PAGE_OFFSET |
                           AGE_KERNEL_PROFILE_HAS_VMA_MODEL |
                           AGE_KERNEL_PROFILE_HAS_MODULE_MODEL;
    bool current_layout;

    if (!profile || profile->magic != AGE_KERNEL_PROFILE_MAGIC ||
        (profile->version != AGE_KERNEL_PROFILE_VERSION &&
         profile->version != AGE_KERNEL_PROFILE_LEGACY_VERSION) ||
        profile->struct_size < 160U || (profile->flags & ~known_flags) ||
        profile->build_id_size > AGE_KERNEL_BUILD_ID_SIZE ||
        profile->page_shift != 12U ||
        (profile->levels != 3U && profile->levels != 4U) ||
        profile->va_bits != (uint8_t)(profile->page_shift +
                                      profile->levels * 9U) ||
        profile->pa_bits < 32U || profile->pa_bits > 52U ||
        profile->clock_hz > 1000U ||
        (profile->clock_hz && 1000000000U % profile->clock_hz) ||
        profile->physical_end < profile->physical_start ||
        ((profile->flags & AGE_KERNEL_PROFILE_HAS_BUILD_ID) &&
         !profile->build_id_size) ||
        ((profile->flags & AGE_KERNEL_PROFILE_HAS_KERNEL_ROOT) &&
         (profile->kernel_root_pa & ((1ULL << profile->page_shift) - 1U))) ||
        ((profile->flags & AGE_KERNEL_PROFILE_HAS_INIT_TASK) &&
         !profile->init_task_va) ||
        ((profile->flags & AGE_KERNEL_PROFILE_HAS_PAGE_OFFSET) &&
         !profile->page_offset))
        return AGE_EINVAL;
    current_layout = profile->version == AGE_KERNEL_PROFILE_VERSION;
    if (current_layout && profile->struct_size < sizeof(*profile))
        return AGE_EINVAL;
    if ((profile->flags & AGE_KERNEL_PROFILE_HAS_VMA_MODEL) &&
        (!current_layout || profile->struct_size < sizeof(*profile) ||
         !profile->offsets.mm_mt || !profile->offsets.mm_mt_root ||
         !profile->offsets.vma_vm_end ||
         !profile->offsets.vma_vm_flags))
        return AGE_EINVAL;
    if ((profile->flags & AGE_KERNEL_PROFILE_HAS_MODULE_MODEL) &&
        (!current_layout || profile->struct_size < sizeof(*profile) ||
         !profile->modules_head_va || !profile->offsets.module_list ||
         !profile->offsets.module_name || !profile->offsets.module_name_size ||
         profile->offsets.module_name_size > 128U))
        return AGE_EINVAL;
    if (profile->physical_end && profile->physical_end <= profile->physical_start)
        return AGE_EINVAL;
    return AGE_OK;
}

#endif
