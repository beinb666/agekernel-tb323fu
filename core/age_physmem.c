#include "age/physmem.h"

age_status_t age_physmem_read(const struct age_physmem *memory,
                                  uint64_t physical,
                                  void *buffer,
                                  size_t size)
{
    if (!memory || !memory->read || (!buffer && size) ||
        physical > UINT64_MAX - size)
        return AGE_EINVAL;
    if (!size)
        return AGE_OK;
    return memory->read(memory->context, physical, buffer, size);
}
