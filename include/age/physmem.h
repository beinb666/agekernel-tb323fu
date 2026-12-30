#ifndef AGE_PHYSMEM_H
#define AGE_PHYSMEM_H

#include "age/arm64_pt.h"

struct age_physmem {
    void *context;
    age_phys_read_fn read;
};

age_status_t age_physmem_read(const struct age_physmem *memory,
                                  uint64_t physical,
                                  void *buffer,
                                  size_t size);

#endif
