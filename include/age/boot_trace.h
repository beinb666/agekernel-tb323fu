#ifndef AGE_BOOT_TRACE_H
#define AGE_BOOT_TRACE_H

#include "age/types.h"

#define AGE_BOOT_TRACE_MAGIC 0x54454741U
#define AGE_BOOT_TRACE_VERSION 1U
#define AGE_BOOT_TRACE_REGION_SIZE 4096U
#define AGE_BOOT_TRACE_CAPACITY 84U

enum age_boot_stage {
    AGE_BOOT_STAGE_OUTER_ENTRY = 1,
    AGE_BOOT_STAGE_FIRMWARE_VALIDATED,
    AGE_BOOT_STAGE_DTB_RELOCATED,
    AGE_BOOT_STAGE_INNER_RELOCATED,
    AGE_BOOT_STAGE_INNER_ENTRY,
    AGE_BOOT_STAGE_KERNEL_VALIDATED,
    AGE_BOOT_STAGE_KERNEL_COPIED,
    AGE_BOOT_STAGE_RESIDENT_STARTING,
    AGE_BOOT_STAGE_RESIDENT_READY,
    AGE_BOOT_STAGE_LINUX_HANDOFF,
    AGE_BOOT_STAGE_IPC_SELFTEST,
    AGE_BOOT_STAGE_STANDALONE_HOLD,
};

#define AGE_BOOT_STAGE_FAILURE UINT32_C(0x80000000)

enum age_boot_error {
    AGE_BOOT_ERROR_NONE = 0,
    AGE_BOOT_ERROR_FIRMWARE_BOUNDS = 1,
    AGE_BOOT_ERROR_FIRMWARE_MANIFEST,
    AGE_BOOT_ERROR_FIRMWARE_CRC,
    AGE_BOOT_ERROR_DTB_INVALID,
    AGE_BOOT_ERROR_INITRD_COLLISION,
    AGE_BOOT_ERROR_MEMORY_LAYOUT,
    AGE_BOOT_ERROR_DTB_RELOCATION,
    AGE_BOOT_ERROR_CACHE_MAINTENANCE,
    AGE_BOOT_ERROR_INNER_IMAGE,
    AGE_BOOT_ERROR_KERNEL_IMAGE,
    AGE_BOOT_ERROR_KERNEL_COLLISION,
    AGE_BOOT_ERROR_PSCI_DISCOVERY,
    AGE_BOOT_ERROR_RESIDENT_CPU,
    AGE_BOOT_ERROR_RESIDENT_START,
    AGE_BOOT_ERROR_RESIDENT_TIMEOUT,
    AGE_BOOT_ERROR_RESIDENT_PANIC,
};

struct age_boot_trace_record {
    uint64_t sequence;
    uint64_t generation;
    uint64_t counter;
    uint64_t detail0;
    uint64_t detail1;
    uint32_t stage;
    int32_t status;
};

struct age_boot_trace {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t capacity;
    uint64_t generation;
    uint64_t next_sequence;
    uint64_t dropped_records;
    struct age_boot_trace_record records[AGE_BOOT_TRACE_CAPACITY];
};

_Static_assert(sizeof(struct age_boot_trace) <= AGE_BOOT_TRACE_REGION_SIZE,
               "Arrogance boot trace exceeds its reserved page");

static inline void age_boot_trace_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size-- > 0U)
        *bytes++ = 0U;
}

static inline int age_boot_trace_valid(const struct age_boot_trace *trace)
{
    return trace && trace->magic == AGE_BOOT_TRACE_MAGIC &&
           trace->version == AGE_BOOT_TRACE_VERSION &&
           trace->struct_size == sizeof(*trace) &&
           trace->capacity == AGE_BOOT_TRACE_CAPACITY &&
           trace->generation != 0U && trace->next_sequence != 0U;
}

static inline void age_boot_trace_begin(struct age_boot_trace *trace)
{
    uint64_t generation = 1U;

    if (!trace)
        return;
    if (age_boot_trace_valid(trace) &&
        trace->generation != ~(uint64_t)0)
        generation = trace->generation + 1U;
    if (!age_boot_trace_valid(trace))
        age_boot_trace_zero(trace, sizeof(*trace));
    trace->magic = AGE_BOOT_TRACE_MAGIC;
    trace->version = AGE_BOOT_TRACE_VERSION;
    trace->struct_size = sizeof(*trace);
    trace->capacity = AGE_BOOT_TRACE_CAPACITY;
    trace->generation = generation;
    if (trace->next_sequence == 0U ||
        trace->next_sequence == ~(uint64_t)0)
        trace->next_sequence = 1U;
}

static inline void age_boot_trace_append(struct age_boot_trace *trace,
                                           uint32_t stage,
                                           int32_t status,
                                           uint64_t counter,
                                           uint64_t detail0,
                                           uint64_t detail1)
{
    struct age_boot_trace_record *record;
    uint64_t sequence;

    if (!age_boot_trace_valid(trace))
        return;
    /*
     * outer_main() and age_main() execute on the boot CPU with the MMU off
     * (SCTLR_EL1.M == 0), where ARMv8 treats all accesses as Device-nGnRnE.
     * Exclusive load/store (ldxr/stxr) on Device-nGnRnE is CONSTRAINED
     * UNPREDICTABLE and spins forever on Qualcomm Oryon (SM8750).  The boot
     * trace is single-writer, so plain non-exclusive accesses plus a release
     * fence preserve ordering without exclusive monitors.
     */
    sequence = trace->next_sequence;
    if (sequence == 0U || sequence == ~(uint64_t)0) {
        sequence = 1U;
        trace->next_sequence = 2U;
    } else {
        trace->next_sequence = sequence + 1U;
    }
    record = &trace->records[(sequence - 1U) % AGE_BOOT_TRACE_CAPACITY];
    record->sequence = 0U;
    record->generation = trace->generation;
    record->counter = counter;
    record->detail0 = detail0;
    record->detail1 = detail1;
    record->stage = stage;
    record->status = status;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&record->sequence, sequence, __ATOMIC_RELEASE);
    if (sequence > AGE_BOOT_TRACE_CAPACITY)
        trace->dropped_records = sequence - AGE_BOOT_TRACE_CAPACITY;
}

#endif
