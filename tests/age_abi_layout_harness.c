#include <stddef.h>
#include <stdio.h>

#include "age/interfaces.h"
#include "age/kernel_profile.h"
#include "age/xox_format.h"

_Static_assert(sizeof(void *) == 8U, "ABI harness requires LP64");
_Static_assert(sizeof(struct age_kernel_profile) == 256U,
               "kernel profile layout changed");
_Static_assert(sizeof(struct age_async_claim) == 88U,
               "async claim layout changed");
_Static_assert(sizeof(struct age_memory_ops_v1) == 152U,
               "memory interface layout changed");
_Static_assert(sizeof(struct age_scheduler_ops_v1) == 32U,
               "scheduler interface layout changed");
_Static_assert(sizeof(struct age_process_ops_v1) == 88U,
               "process interface layout changed");
_Static_assert(offsetof(struct age_xox_runtime, async_submit_priority) ==
                   280U,
               "runtime 4.10 tail moved");
_Static_assert(offsetof(struct age_xox_runtime, query_interface) == 288U,
               "runtime 4.11 tail moved");
_Static_assert(sizeof(struct age_xox_runtime) == 296U,
               "runtime size changed");

int main(void)
{
    puts("age ABI layout harness: OK");
    return 0;
}
