#ifndef AGE_MMU_H
#define AGE_MMU_H

#include "age/types.h"

enum age_mmu_protection {
    AGE_MMU_RW_NX = 0,
    AGE_MMU_RO_NX,
    AGE_MMU_RO_X,
    AGE_MMU_NONE,
};

age_status_t age_mmu_enable(void);
age_status_t age_mmu_protect(void *address,
                                 size_t size,
                                 enum age_mmu_protection protection);
age_status_t age_mmu_map_device(uint64_t address, size_t size);
age_status_t age_mmu_map_ram_page(uint64_t physical, void **address_out);
/* 窗口已映射时直接换页：只做一次 TLB 失效，连续读多页时省掉一半屏障。 */
age_status_t age_mmu_remap_ram_page(uint64_t physical, void **address_out);
bool age_mmu_phys_window_active(void);
/* 线性预映射窗口：成功时返回可直接 memcpy 的 VA，无需 TLB 操作。 */
bool age_mmu_linear_window(uint64_t physical, size_t size, void **address_out);
age_status_t age_mmu_unmap_ram_page(void);

#endif
