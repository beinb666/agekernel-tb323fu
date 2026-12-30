#ifndef AGE_PSCI_H
#define AGE_PSCI_H

#include "age/types.h"

#define AGE_PSCI_CONDUIT_SMC 1U
#define AGE_PSCI_CONDUIT_HVC 2U
#define AGE_PSCI_CPU_ON_64 0xc4000003U
#define AGE_PSCI_SYSTEM_RESET 0x84000009U

static inline int64_t age_psci_call(uint32_t conduit,
                                      uint64_t function,
                                      uint64_t argument0,
                                      uint64_t argument1,
                                      uint64_t argument2)
{
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = function;
    register uint64_t x1 __asm__("x1") = argument0;
    register uint64_t x2 __asm__("x2") = argument1;
    register uint64_t x3 __asm__("x3") = argument2;

    if (conduit == AGE_PSCI_CONDUIT_HVC)
        __asm__ volatile("hvc #0"
                         : "+r"(x0)
                         : "r"(x1), "r"(x2), "r"(x3)
                         : "memory");
    else if (conduit == AGE_PSCI_CONDUIT_SMC)
        __asm__ volatile("smc #0"
                         : "+r"(x0)
                         : "r"(x1), "r"(x2), "r"(x3)
                         : "memory");
    else
        return -1;
    return (int64_t)x0;
#else
    (void)conduit;
    (void)function;
    (void)argument0;
    (void)argument1;
    (void)argument2;
    return -1;
#endif
}

#endif
