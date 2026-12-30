#ifndef AGE_TYPES_H
#define AGE_TYPES_H

#ifdef __KERNEL__
#include <linux/types.h>
/* Kernels get SIZE_MAX/UINTPTR_MAX from <linux/limits.h>, but not the
 * fixed-width maxima.  Every AGE translation unit includes this header, so
 * supplying them here is what lets shared code keep using the standard names. */
#include <linux/limits.h>
#ifndef UINT64_MAX
#define UINT64_MAX ((uint64_t)-1)
#endif
#ifndef UINT32_MAX
#define UINT32_MAX ((uint32_t)-1)
#endif
#ifndef UINT16_MAX
#define UINT16_MAX ((uint16_t)-1)
#endif
#ifndef UINT8_MAX
#define UINT8_MAX ((uint8_t)-1)
#endif
#ifndef INT64_MAX
#define INT64_MAX 9223372036854775807LL
#define INT64_MIN (-9223372036854775807LL - 1)
#endif
#ifndef INT32_MAX
#define INT32_MAX 2147483647
#define INT32_MIN (-2147483647 - 1)
#endif
#ifndef INT16_MAX
#define INT16_MAX 32767
#define INT16_MIN (-32768)
#endif
#ifndef INT8_MAX
#define INT8_MAX 127
#define INT8_MIN (-128)
#endif
typedef u8 uint8_t;
typedef u16 uint16_t;
typedef u32 uint32_t;
typedef u64 uint64_t;
typedef s32 int32_t;
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#endif

#define AGE_ABI_MAJOR 4U
#define AGE_ABI_MINOR 12U
#define AGE_ABI_VERSION ((AGE_ABI_MAJOR << 16) | AGE_ABI_MINOR)

typedef int32_t age_status_t;
typedef uint64_t age_module_id_t;
typedef uint64_t age_patch_id_t;

enum age_status {
    AGE_OK = 0,
    AGE_EINVAL = -1,
    AGE_ENOMEM = -2,
    AGE_ENOENT = -3,
    AGE_EEXIST = -4,
    AGE_EBUSY = -5,
    AGE_EPERM = -6,
    AGE_EVERSION = -7,
    AGE_EQUARANTINED = -8,
    AGE_ESTALE = -9,
    AGE_ENOSPC = -10,
    AGE_ESTATE = -11,
    AGE_ETIMEOUT = -12,
    AGE_EPANIC = -13,
    AGE_ENOTSUP = -14,
    AGE_ECORRUPT = -15,
    AGE_EPENDING = -16,
};

enum age_fault_reason {
    AGE_FAULT_MODULE_EXCEPTION = 1,
    AGE_FAULT_WATCHDOG_TIMEOUT,
    AGE_FAULT_ENVIRONMENT_CORRUPTION,
    AGE_FAULT_PATCH_FAILURE,
    AGE_FAULT_CORE_INVARIANT,
};

#define AGE_FAULT_FLAG_DEGRADED_CAPTURE (1U << 0)

struct age_fault_report {
    uint32_t reason;
    uint32_t flags;
    age_module_id_t suspected_module;
    age_patch_id_t suspected_patch;
    uint64_t pc;
    uint64_t lr;
    uint64_t sp;
    uint64_t esr;
    uint64_t far;
};

struct age_uuid {
    uint8_t bytes[16];
};

struct age_identity {
    struct age_uuid uuid;
    uint8_t build_hash[32];
};

static inline uint32_t age_version(uint16_t major, uint16_t minor)
{
    return ((uint32_t)major << 16) | minor;
}

static inline uint16_t age_version_major(uint32_t version)
{
    return (uint16_t)(version >> 16);
}

static inline uint16_t age_version_minor(uint32_t version)
{
    return (uint16_t)version;
}

#endif
