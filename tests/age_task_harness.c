#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "age/task.h"

#define MEMORY_SIZE (128U * 1024U)
#define PAGE_OFFSET 0x1000000000ULL
#define PHYSICAL_START 0x1000ULL
#define DESC_VALID (1ULL << 0)
#define DESC_TABLE (1ULL << 1)

struct memory {
    unsigned char bytes[MEMORY_SIZE];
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

static uint64_t *at(struct memory *memory, uint64_t physical)
{
    return (uint64_t *)&memory->bytes[physical];
}

static uint64_t kva(uint64_t physical)
{
    return PAGE_OFFSET + physical - PHYSICAL_START;
}

static void install_page(struct memory *memory,
                         uint64_t virtual_address,
                         uint64_t physical)
{
    uint32_t l0 = (uint32_t)((virtual_address >> 39) & 0x1ffU);
    uint32_t l1 = (uint32_t)((virtual_address >> 30) & 0x1ffU);
    uint32_t l2 = (uint32_t)((virtual_address >> 21) & 0x1ffU);
    uint32_t l3 = (uint32_t)((virtual_address >> 12) & 0x1ffU);

    *at(memory, 0x9000U + l0 * 8U) = 0xa000U | DESC_VALID | DESC_TABLE;
    *at(memory, 0xa000U + l1 * 8U) = 0xb000U | DESC_VALID | DESC_TABLE;
    *at(memory, 0xb000U + l2 * 8U) = 0xc000U | DESC_VALID | DESC_TABLE;
    *at(memory, 0xc000U + l3 * 8U) =
        physical | DESC_VALID | DESC_TABLE;
}

static void profile_init(struct age_kernel_profile *profile)
{
    memset(profile, 0, sizeof(*profile));
    profile->magic = AGE_KERNEL_PROFILE_MAGIC;
    profile->version = AGE_KERNEL_PROFILE_VERSION;
    profile->struct_size = sizeof(*profile);
    profile->flags = AGE_KERNEL_PROFILE_HAS_KERNEL_ROOT |
                     AGE_KERNEL_PROFILE_HAS_INIT_TASK |
                     AGE_KERNEL_PROFILE_HAS_PAGE_OFFSET;
    profile->page_shift = 12U;
    profile->levels = 4U;
    profile->va_bits = 48U;
    profile->pa_bits = 48U;
    profile->kernel_root_pa = 0x9000U;
    profile->init_task_va = kva(0x4000U);
    profile->page_offset = PAGE_OFFSET;
    profile->physical_start = PHYSICAL_START;
    profile->physical_end = 0x20000U;
    profile->clock_hz = 100U;
    profile->offsets.task_tasks = 0x10U;
    profile->offsets.task_pid = 0x20U;
    profile->offsets.task_tgid = 0x24U;
    profile->offsets.task_mm = 0x28U;
    profile->offsets.task_start_boottime = 0x30U;
    profile->offsets.mm_pgd = 0x10U;
}

static int test_task(void)
{
    struct memory memory;
    struct age_kernel_profile profile;
    struct age_trace_backend backend;
    struct age_trace trace;
    struct age_task_selector selector;
    struct age_task_handle handle;
    struct age_trace_policy policy;
    unsigned char value[8] = {0};
    const unsigned char replacement[4] = {0x41U, 0x42U, 0x43U, 0x44U};
    uint64_t target_va = kva(0xa000U);

    memset(&memory, 0, sizeof(memory));
    profile_init(&profile);
    *at(&memory, 0x4010U) = kva(0x5010U);
    *at(&memory, 0x5010U) = kva(0x4010U);
    *(int32_t *)&memory.bytes[0x4020U] = 1;
    *(int32_t *)&memory.bytes[0x5020U] = 123;
    *(int32_t *)&memory.bytes[0x5024U] = 123;
    *at(&memory, 0x5028U) = kva(0x7000U);
    *at(&memory, 0x5030U) = 770000000ULL;
    *at(&memory, 0x7010U) = kva(0x9000U);
    memcpy(&memory.bytes[0xd000U], "TASKDATA", 8U);
    install_page(&memory, target_va, 0xd000U);

    memset(&backend, 0, sizeof(backend));
    backend.abi_version = AGE_TRACE_ABI_VERSION;
    backend.struct_size = sizeof(backend);
    backend.context = &memory;
    backend.read = read_memory;
    backend.write = write_memory;
    age_trace_default_policy(&policy);
    CHECK(age_trace_init(&trace, &backend, &policy, &profile) == AGE_OK);
    selector.abi_version = AGE_TASK_ABI_VERSION;
    selector.struct_size = sizeof(selector);
    selector.pid = 123U;
    selector.flags = AGE_TASK_REQUIRE_START_TIME;
    selector.start_time = 77U;
    CHECK(age_task_open(&trace, &selector, &handle) == AGE_OK);
    CHECK(handle.pid == 123U && handle.tgid == 123U);
    CHECK(age_task_read(&trace, &handle, target_va, value, sizeof(value)) ==
          AGE_OK);
    CHECK(memcmp(value, "TASKDATA", sizeof(value)) == 0);
    CHECK(age_task_validate(&trace, &handle) == AGE_OK);
    selector.start_time = 78U;
    CHECK(age_task_open(&trace, &selector, &handle) == AGE_ENOENT);

    age_trace_default_policy(&policy);
    policy.flags |= AGE_TRACE_ALLOW_PHYS_WRITE;
    CHECK(age_trace_set_policy(&trace, &policy) == AGE_OK);
    CHECK(age_task_validate(&trace, &handle) == AGE_ESTALE);
    selector.start_time = 77U;
    CHECK(age_task_refresh(&trace, &handle, &handle) == AGE_OK);
    CHECK(age_task_write(&trace, &handle, target_va, replacement,
                           sizeof(replacement)) == AGE_OK);
    CHECK(memcmp(&memory.bytes[0xd000U], replacement, sizeof(replacement)) == 0);
    return 0;
}

int main(void)
{
    CHECK(test_task() == 0);
    printf("age task harness: OK\n");
    return 0;
}
