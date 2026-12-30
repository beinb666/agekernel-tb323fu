#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "age/trace.h"

#define MEMORY_SIZE (128U * 1024U)
#define DESC_VALID (1ULL << 0)
#define DESC_TABLE (1ULL << 1)

struct memory {
    unsigned char bytes[MEMORY_SIZE];
    uint64_t epoch;
};

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (!(expression)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,        \
                    __LINE__, #expression);                                  \
            return 1;                                                         \
        }                                                                     \
    } while (0)

static age_status_t read_memory(void *context,
                                  uint64_t physical,
                                  void *buffer,
                                  size_t size)
{
    struct memory *memory = context;

    if (physical > MEMORY_SIZE || size > MEMORY_SIZE - physical)
        return AGE_ECORRUPT;
    memcpy(buffer, &memory->bytes[physical], size);
    return AGE_OK;
}

static age_status_t write_memory(void *context,
                                   uint64_t physical,
                                   const void *buffer,
                                   size_t size)
{
    struct memory *memory = context;

    if (physical > MEMORY_SIZE || size > MEMORY_SIZE - physical)
        return AGE_ECORRUPT;
    memcpy(&memory->bytes[physical], buffer, size);
    return AGE_OK;
}

static uint64_t *entry(struct memory *memory, uint64_t physical)
{
    return (uint64_t *)&memory->bytes[physical];
}

static uint64_t memory_epoch(void *context)
{
    return ((struct memory *)context)->epoch;
}

static void install_page(struct memory *memory,
                         uint64_t virtual_address,
                         uint64_t physical)
{
    uint32_t l0 = (uint32_t)((virtual_address >> 39) & 0x1ffU);
    uint32_t l1 = (uint32_t)((virtual_address >> 30) & 0x1ffU);
    uint32_t l2 = (uint32_t)((virtual_address >> 21) & 0x1ffU);
    uint32_t l3 = (uint32_t)((virtual_address >> 12) & 0x1ffU);

    *entry(memory, 0x1000U + l0 * 8U) = 0x2000U | DESC_VALID | DESC_TABLE;
    *entry(memory, 0x2000U + l1 * 8U) = 0x3000U | DESC_VALID | DESC_TABLE;
    *entry(memory, 0x3000U + l2 * 8U) = 0x4000U | DESC_VALID | DESC_TABLE;
    *entry(memory, 0x4000U + l3 * 8U) =
        physical | DESC_VALID | DESC_TABLE;
}

static void profile_init(struct age_kernel_profile *profile)
{
    memset(profile, 0, sizeof(*profile));
    profile->magic = AGE_KERNEL_PROFILE_MAGIC;
    profile->version = AGE_KERNEL_PROFILE_VERSION;
    profile->struct_size = sizeof(*profile);
    profile->flags = AGE_KERNEL_PROFILE_HAS_KERNEL_ROOT |
                     AGE_KERNEL_PROFILE_HAS_INIT_TASK;
    profile->page_shift = 12U;
    profile->levels = 4U;
    profile->va_bits = 48U;
    profile->pa_bits = 48U;
    profile->kernel_root_pa = 0x1000U;
    profile->init_task_va = 0xffff000000001000ULL;
    profile->physical_start = 0U;
    profile->physical_end = MEMORY_SIZE;
}

static int test_trace(void)
{
    struct memory memory;
    struct age_kernel_profile profile;
    struct age_trace_backend backend;
    struct age_trace_policy policy;
    struct age_trace_snapshot snapshot;
    struct age_trace trace;
    struct age_arm64_translation translation;
    uint64_t virtual_address = 0x0000001234567000ULL + 0x678U;
    unsigned char value[8] = {0};
    unsigned char replacement[4] = {0xa1U, 0xb2U, 0xc3U, 0xd4U};
    unsigned char cross_page[4] = {1U, 2U, 3U, 4U};
    uint64_t next_virtual = (virtual_address & ~0xfffULL) + 0x1000U;
    uint32_t next_l3 = (uint32_t)((next_virtual >> 12) & 0x1ffU);

    memset(&memory, 0, sizeof(memory));
    memory.epoch = 1U;
    profile_init(&profile);
    install_page(&memory, virtual_address, 0x9000U);
    install_page(&memory, next_virtual, 0xa000U);
    *entry(&memory, 0x4000U + next_l3 * 8U) |= 1ULL << 7;
    memcpy(&memory.bytes[0x9678U], "TRACE!!", 7U);
    memset(&backend, 0, sizeof(backend));
    backend.abi_version = AGE_TRACE_ABI_VERSION;
    backend.struct_size = sizeof(backend);
    backend.context = &memory;
    backend.read = read_memory;
    backend.write = write_memory;
    backend.live_epoch = memory_epoch;
    age_trace_default_policy(&policy);
    CHECK(age_trace_init(&trace, &backend, &policy, &profile) == AGE_OK);
    CHECK(age_trace_snapshot_begin(&trace, &snapshot) == AGE_OK);
    CHECK(age_trace_read_virtual(&trace, &snapshot, 0U, virtual_address,
                                   value, sizeof(value)) == AGE_OK);
    CHECK(memcmp(value, "TRACE!!", 7U) == 0);
    CHECK(age_trace_translate(&trace, &snapshot, 0U, virtual_address,
                                &translation) == AGE_OK);
    CHECK(translation.physical == 0x9678U);
    CHECK(age_trace_phys_write(&trace, &snapshot, 0x200U, replacement,
                                 sizeof(replacement)) == AGE_EPERM);
    CHECK(age_trace_snapshot_end(&trace, &snapshot) == AGE_OK);
    CHECK(age_trace_phys_read(&trace, &snapshot, 0x200U, value, 1U) ==
          AGE_ESTALE);

    policy.flags |= AGE_TRACE_ALLOW_PHYS_WRITE |
                    AGE_TRACE_REQUIRE_SNAPSHOT;
    CHECK(age_trace_set_policy(&trace, &policy) == AGE_OK);
    CHECK(age_trace_snapshot_begin(&trace, &snapshot) == AGE_OK);
    CHECK(age_trace_phys_write(&trace, &snapshot, 0x200U, replacement,
                                 sizeof(replacement)) == AGE_OK);
    CHECK(memcmp(&memory.bytes[0x200U], replacement, sizeof(replacement)) == 0);
    memory.bytes[0x9ffeU] = 0x55U;
    memory.bytes[0x9fffU] = 0x66U;
    CHECK(age_trace_write_virtual(
              &trace, &snapshot, 0U,
              (virtual_address & ~0xfffULL) + 0xffeU, cross_page,
              sizeof(cross_page)) == AGE_EPERM);
    CHECK(memory.bytes[0x9ffeU] == 0x55U &&
          memory.bytes[0x9fffU] == 0x66U);
    CHECK(age_trace_phys_read(&trace, NULL, 0x200U, value, 1U) ==
          AGE_ESTALE);
    CHECK(age_trace_phys_read(&trace, &snapshot, MEMORY_SIZE - 2U, value,
                                sizeof(value)) == AGE_EINVAL);

    policy.flags &= ~AGE_TRACE_REQUIRE_PHYS_RANGE;
    policy.max_transfer = 4U;
    CHECK(age_trace_set_policy(&trace, &policy) == AGE_OK);
    CHECK(age_trace_phys_read(&trace, NULL, 0x200U, value, 5U) ==
          AGE_ENOSPC);
    CHECK(age_trace_snapshot_begin(&trace, &snapshot) == AGE_OK);
    CHECK(age_trace_read_virtual(&trace, &snapshot, 0U, virtual_address,
                                   value, 5U) == AGE_ENOSPC);
    ++memory.epoch;
    CHECK(age_trace_phys_read(&trace, &snapshot, 0x200U, value, 1U) ==
          AGE_ESTALE);
    CHECK(age_trace_snapshot_end(&trace, &snapshot) == AGE_ESTALE);
    return 0;
}

int main(void)
{
    CHECK(test_trace() == 0);
    printf("age trace harness: OK\n");
    return 0;
}
