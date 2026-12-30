#include <stdio.h>
#include <string.h>

#include "age/arm64_pt.h"
#include "age/kernel_profile.h"
#include "age/physmem.h"

#define MEMORY_SIZE (128U * 1024U)
#define DESC_VALID (1ULL << 0)
#define DESC_TABLE (1ULL << 1)

struct memory {
    unsigned char bytes[MEMORY_SIZE];
    age_status_t failure;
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

    if (memory->failure != AGE_OK)
        return memory->failure;
    if (physical > MEMORY_SIZE || size > MEMORY_SIZE - physical)
        return AGE_ECORRUPT;
    memcpy(buffer, &memory->bytes[physical], size);
    return AGE_OK;
}

static uint64_t *entry(struct memory *memory, uint64_t physical)
{
    return (uint64_t *)&memory->bytes[physical];
}

static void install_page(struct memory *memory,
                         uint64_t root,
                         uint64_t level_one,
                         uint64_t level_two,
                         uint64_t level_three,
                         uint64_t virtual_address,
                         uint64_t physical)
{
    uint32_t l0 = (uint32_t)((virtual_address >> 39) & 0x1ffU);
    uint32_t l1 = (uint32_t)((virtual_address >> 30) & 0x1ffU);
    uint32_t l2 = (uint32_t)((virtual_address >> 21) & 0x1ffU);
    uint32_t l3 = (uint32_t)((virtual_address >> 12) & 0x1ffU);

    *entry(memory, root + l0 * 8U) = level_one | DESC_VALID | DESC_TABLE;
    *entry(memory, level_one + l1 * 8U) =
        level_two | DESC_VALID | DESC_TABLE;
    *entry(memory, level_two + l2 * 8U) =
        level_three | DESC_VALID | DESC_TABLE;
    *entry(memory, level_three + l3 * 8U) =
        physical | DESC_VALID | DESC_TABLE;
}

static int test_profile(void)
{
    struct age_kernel_profile profile;
    uint8_t build_id[4] = {1U, 2U, 3U, 4U};

    memset(&profile, 0, sizeof(profile));
    profile.magic = AGE_KERNEL_PROFILE_MAGIC;
    profile.version = AGE_KERNEL_PROFILE_VERSION;
    profile.struct_size = sizeof(profile);
    profile.flags = AGE_KERNEL_PROFILE_HAS_BUILD_ID;
    profile.build_id_size = sizeof(build_id);
    profile.page_shift = 12U;
    profile.levels = 4U;
    profile.va_bits = 48U;
    profile.pa_bits = 48U;
    memcpy(profile.build_id, build_id, sizeof(build_id));
    CHECK(age_kernel_profile_validate(&profile) == AGE_OK);
    CHECK(age_kernel_profile_build_id_equal(&profile, build_id,
                                              sizeof(build_id)));
    profile.version = AGE_KERNEL_PROFILE_LEGACY_VERSION;
    profile.struct_size = 160U;
    CHECK(age_kernel_profile_validate(&profile) == AGE_OK);
    profile.version = age_version(1, 3);
    CHECK(age_kernel_profile_validate(&profile) == AGE_EINVAL);
    return 0;
}

static int test_page_and_block(void)
{
    struct memory memory;
    struct age_arm64_pt_config config = {12U, 4U, 48U, 48U};
    struct age_arm64_translation translation;
    uint64_t virtual_address = 0x0000001234567000ULL + 0x678U;
    age_status_t status;

    memset(&memory, 0, sizeof(memory));
    install_page(&memory, 0x1000U, 0x2000U, 0x3000U, 0x4000U,
                 virtual_address, 0x9000U);
    status = age_arm64_pt_translate(&config, read_memory, &memory, 0x1000U,
                                      virtual_address, &translation);
    CHECK(status == AGE_OK);
    CHECK(translation.physical == 0x9678U);
    CHECK(translation.page_size == 4096U);
    CHECK(translation.level == 3U);

    memset(&memory, 0, sizeof(memory));
    *entry(&memory, 0x1000U) = 0x2000U | DESC_VALID | DESC_TABLE;
    *entry(&memory, 0x2000U + ((virtual_address >> 30) & 0x1ffU) * 8U) =
        0x40000000U | DESC_VALID;
    status = age_arm64_pt_translate(&config, read_memory, &memory, 0x1000U,
                                      virtual_address, &translation);
    CHECK(status == AGE_OK);
    CHECK(translation.physical ==
          (0x40000000U | (virtual_address & ((1ULL << 30) - 1ULL))));
    CHECK(translation.page_size == 1ULL << 30);
    CHECK(translation.level == 1U);

    *entry(&memory, 0x2000U + ((virtual_address >> 30) & 0x1ffU) * 8U) =
        0x40001000U | DESC_VALID;
    status = age_arm64_pt_translate(&config, read_memory, &memory, 0x1000U,
                                      virtual_address, &translation);
    CHECK(status == AGE_ECORRUPT);
    return 0;
}

static int test_three_level_and_errors(void)
{
    struct memory memory;
    struct age_arm64_pt_config config = {12U, 3U, 39U, 48U};
    struct age_arm64_translation translation;
    uint64_t virtual_address = 0x000000123456789ULL;
    age_status_t status;

    memset(&memory, 0, sizeof(memory));
    *entry(&memory, 0x5000U + ((virtual_address >> 30) & 0x1ffU) * 8U) =
        0x6000U | DESC_VALID | DESC_TABLE;
    *entry(&memory, 0x6000U + ((virtual_address >> 21) & 0x1ffU) * 8U) =
        0x800000U | DESC_VALID;
    status = age_arm64_pt_translate(&config, read_memory, &memory, 0x5000U,
                                      virtual_address, &translation);
    CHECK(status == AGE_OK);
    CHECK(translation.physical ==
          (0x800000U | (virtual_address & ((1ULL << 21) - 1ULL))));
    CHECK(translation.page_size == 1ULL << 21);
    CHECK(age_arm64_pt_is_canonical(
        &config, ~((1ULL << 39) - 1ULL) | (1ULL << 38) | 0x1234ULL));
    /* ARM64 39-bit TTBR1 lower half (Linux linear map) & TTBR0 upper half (user stack) */
    CHECK(age_arm64_pt_is_canonical(&config, 0xffffff8000001234ULL));
    CHECK(age_arm64_pt_is_canonical(&config, 0x0000007f00001234ULL));
    CHECK(!age_arm64_pt_is_canonical(&config, 1ULL << 39));

    memory.failure = AGE_EPERM;
    status = age_arm64_pt_translate(&config, read_memory, &memory, 0x5000U,
                                      virtual_address, &translation);
    CHECK(status == AGE_EPERM);
    return 0;
}

int main(void)
{
    CHECK(test_profile() == 0);
    CHECK(test_page_and_block() == 0);
    CHECK(test_three_level_and_errors() == 0);
    printf("age arm64 page-table harness: OK\n");
    return 0;
}
