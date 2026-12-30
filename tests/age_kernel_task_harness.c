#include <stdio.h>
#include <string.h>

#include "age/kernel_task.h"

#define MEMORY_SIZE (128U * 1024U)
#define PAGE_OFFSET 0x1000000000ULL
#define PHYSICAL_START 0x1000ULL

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

static uint64_t *at(struct memory *memory, uint64_t physical)
{
    return (uint64_t *)&memory->bytes[physical];
}

static uint64_t kva(uint64_t physical)
{
    return PAGE_OFFSET + physical - PHYSICAL_START;
}

static int test_profile_and_process(void)
{
    struct memory memory;
    struct age_kernel_profile profile;
    struct age_kernel_process process;
    uint64_t root;
    age_status_t status;

    memset(&memory, 0, sizeof(memory));
    memset(&profile, 0, sizeof(profile));
    profile.magic = AGE_KERNEL_PROFILE_MAGIC;
    profile.version = AGE_KERNEL_PROFILE_VERSION;
    profile.struct_size = sizeof(profile);
    profile.flags = AGE_KERNEL_PROFILE_HAS_KERNEL_ROOT |
                    AGE_KERNEL_PROFILE_HAS_INIT_TASK |
                    AGE_KERNEL_PROFILE_HAS_PAGE_OFFSET;
    profile.page_shift = 12U;
    profile.levels = 4U;
    profile.va_bits = 48U;
    profile.pa_bits = 48U;
    profile.kernel_root_pa = 0x1000U;
    profile.init_task_va = kva(0x4000U);
    profile.page_offset = PAGE_OFFSET;
    profile.physical_start = PHYSICAL_START;
    profile.physical_end = 0x20000U;
    profile.clock_hz = 100U;
    profile.offsets.task_tasks = 0x10U;
    profile.offsets.task_pid = 0x20U;
    profile.offsets.task_tgid = 0x24U;
    profile.offsets.task_mm = 0x28U;
    profile.offsets.task_start_boottime = 0x30U;
    profile.offsets.mm_pgd = 0x10U;
    *at(&memory, 0x4010U) = kva(0x5010U);
    *at(&memory, 0x5010U) = kva(0x4010U);
    *(int32_t *)&memory.bytes[0x4020U] = 1;
    *(int32_t *)&memory.bytes[0x4024U] = 1;
    *at(&memory, 0x4028U) = 0;
    *(int32_t *)&memory.bytes[0x5020U] = 123;
    *(int32_t *)&memory.bytes[0x5024U] = 123;
    *at(&memory, 0x5028U) = kva(0x7000U);
    *at(&memory, 0x5030U) = 770000000ULL;
    *at(&memory, 0x7010U) = kva(0x9000U);

    status = age_kernel_profile_validate(&profile);
    CHECK(status == AGE_OK);
    status = age_kernel_profile_va_to_pa(&profile, kva(0x9000U), &root);
    CHECK(status == AGE_OK && root == 0x9000U);
    status = age_kernel_find_process(&profile, read_memory, &memory, 123,
                                       77U, &process);
    CHECK(status == AGE_OK);
    CHECK(process.pid == 123U && process.tgid == 123U);
    CHECK(process.task_va == kva(0x5000U));
    CHECK(process.mm_va == kva(0x7000U));
    CHECK(process.pgd_pa == 0x9000U);
    status = age_kernel_find_process(&profile, read_memory, &memory, 123,
                                       78U, &process);
    CHECK(status == AGE_ENOENT);
    status = age_kernel_find_process(&profile, read_memory, &memory, 999,
                                       0, &process);
    CHECK(status == AGE_ENOENT);
    return 0;
}

int main(void)
{
    CHECK(test_profile_and_process() == 0);
    printf("age kernel task harness: OK\n");
    return 0;
}
