#ifndef AGE_PLATFORM_H
#define AGE_PLATFORM_H

#include "age/types.h"

struct age_platform_info {
    uint64_t gicd_base;
    uint64_t gicd_size;
    uint64_t gicr_base;
    uint64_t gicr_size;
    uint64_t gicr_stride;
    uint32_t timer_intid;
    uint32_t timer_flags;
};

age_status_t age_platform_discover(const void *dtb,
                                       size_t dtb_capacity,
                                       struct age_platform_info *info);

#endif
