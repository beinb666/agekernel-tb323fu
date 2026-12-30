#ifndef AGE_TRACE_H
#define AGE_TRACE_H

#include "age/arm64_pt.h"
#include "age/kernel_profile.h"

#define AGE_TRACE_ABI_VERSION age_version(1, 1)
#define AGE_TRACE_DEFAULT_MAX_TRANSFER (1024U * 1024U)

enum age_trace_policy_flag {
    AGE_TRACE_REQUIRE_PROFILE = 1ULL << 0,
    AGE_TRACE_REQUIRE_PHYS_RANGE = 1ULL << 1,
    AGE_TRACE_LIMIT_TRANSFER = 1ULL << 2,
    AGE_TRACE_REQUIRE_SNAPSHOT = 1ULL << 3,
    AGE_TRACE_ALLOW_PHYS_WRITE = 1ULL << 16,
    AGE_TRACE_ALLOW_PROFILE_REPLACE = 1ULL << 17,
};

#define AGE_TRACE_KNOWN_POLICY_FLAGS \
    (AGE_TRACE_REQUIRE_PROFILE | AGE_TRACE_REQUIRE_PHYS_RANGE | \
     AGE_TRACE_LIMIT_TRANSFER | AGE_TRACE_REQUIRE_SNAPSHOT | \
     AGE_TRACE_ALLOW_PHYS_WRITE | AGE_TRACE_ALLOW_PROFILE_REPLACE)

typedef age_status_t (*age_phys_write_fn)(void *context,
                                               uint64_t physical,
                                               const void *buffer,
                                               size_t size);

struct age_trace_policy {
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t flags;
    uint64_t max_transfer;
};

struct age_trace_backend {
    uint32_t abi_version;
    uint32_t struct_size;
    void *context;
    age_phys_read_fn read;
    age_phys_write_fn write;
    uint64_t (*live_epoch)(void *context);
};

struct age_trace_snapshot {
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t epoch;
    uint32_t profile_version;
    uint32_t flags;
    uint64_t kernel_root_pa;
    uint64_t live_epoch;
};

enum age_trace_snapshot_flag {
    AGE_TRACE_SNAPSHOT_BEST_EFFORT = 1U << 0,
    AGE_TRACE_SNAPSHOT_LIVE_EPOCH = 1U << 1,
};

#define AGE_TRACE_SNAPSHOT_ACTIVE (1U << 31)

struct age_trace {
    uint32_t abi_version;
    uint32_t struct_size;
    struct age_trace_policy policy;
    struct age_trace_backend backend;
    struct age_kernel_profile profile;
    uint64_t epoch;
    uint8_t profile_loaded;
    uint8_t reserved[7];
};

_Static_assert(sizeof(struct age_trace_policy) == 24U,
               "Arrogance trace policy ABI changed");
_Static_assert(sizeof(struct age_trace_backend) == 40U,
               "Arrogance trace backend ABI changed");
_Static_assert(sizeof(struct age_trace_snapshot) == 40U,
               "Arrogance trace snapshot ABI changed");

void age_trace_default_policy(struct age_trace_policy *policy);
age_status_t age_trace_init(struct age_trace *trace,
                                const struct age_trace_backend *backend,
                                const struct age_trace_policy *policy,
                                const struct age_kernel_profile *profile);
age_status_t age_trace_set_policy(struct age_trace *trace,
                                      const struct age_trace_policy *policy);
age_status_t age_trace_profile_install(
    struct age_trace *trace,
    const struct age_kernel_profile *profile);
age_status_t age_trace_snapshot_begin(
    struct age_trace *trace,
    struct age_trace_snapshot *snapshot);
age_status_t age_trace_snapshot_end(
    const struct age_trace *trace,
    struct age_trace_snapshot *snapshot);
age_status_t age_trace_phys_read(const struct age_trace *trace,
                                     const struct age_trace_snapshot *snapshot,
                                     uint64_t physical,
                                     void *buffer,
                                     size_t size);
age_status_t age_trace_phys_write(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t physical,
    const void *buffer,
    size_t size);
age_status_t age_trace_translate(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t root_physical,
    uint64_t virtual_address,
    struct age_arm64_translation *translation);
age_status_t age_trace_read_virtual(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t root_physical,
    uint64_t virtual_address,
    void *buffer,
    size_t size);
age_status_t age_trace_write_virtual(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t root_physical,
    uint64_t virtual_address,
    const void *buffer,
    size_t size);

#endif
