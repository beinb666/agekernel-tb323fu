#include "age/arm64_pt.h"

#define AGE_ARM64_DESC_VALID (1ULL << 0)
#define AGE_ARM64_DESC_TABLE (1ULL << 1)
#define AGE_ARM64_DESC_USER (1ULL << 6)
#define AGE_ARM64_DESC_READ_ONLY (1ULL << 7)
#define AGE_ARM64_DESC_ACCESS_FLAG (1ULL << 10)
#define AGE_ARM64_DESC_PXN (1ULL << 53)
#define AGE_ARM64_INDEX_MASK 0x1ffULL

static uint32_t age_arm64_access(uint64_t descriptor)
{
    uint32_t access = AGE_ARM64_ACCESS_READ;

    if (!(descriptor & AGE_ARM64_DESC_READ_ONLY))
        access |= AGE_ARM64_ACCESS_WRITE;
    if (!(descriptor & AGE_ARM64_DESC_PXN))
        access |= AGE_ARM64_ACCESS_EXECUTE;
    if (descriptor & AGE_ARM64_DESC_USER)
        access |= AGE_ARM64_ACCESS_USER;
    if (descriptor & AGE_ARM64_DESC_ACCESS_FLAG)
        access |= AGE_ARM64_ACCESS_ACCESSED;
    return access;
}

static bool age_arm64_mask_from_bits(uint8_t bits, uint64_t *mask)
{
    if (!mask || bits < 12U || bits > 52U)
        return false;
    *mask = ((1ULL << bits) - 1ULL) & ~((1ULL << 12U) - 1ULL);
    return true;
}

age_status_t age_arm64_pt_validate_config(
    const struct age_arm64_pt_config *config)
{
    if (!config || config->page_shift != 12U ||
        (config->levels != 3U && config->levels != 4U) ||
        config->va_bits != (uint8_t)(config->page_shift +
                                     config->levels * 9U) ||
        config->pa_bits < 32U || config->pa_bits > 52U)
        return AGE_EINVAL;
    return AGE_OK;
}

bool age_arm64_pt_is_canonical(const struct age_arm64_pt_config *config,
                                 uint64_t virtual_address)
{
    uint64_t low_mask;

    if (age_arm64_pt_validate_config(config) != AGE_OK ||
        config->va_bits >= 64U)
        return false;
    low_mask = (1ULL << config->va_bits) - 1ULL;
    /* ARMv8 TTBR0 uses upper bits all-0; TTBR1 uses upper bits all-1. */
    return (virtual_address & ~low_mask) == 0ULL ||
           (virtual_address & ~low_mask) == ~low_mask;
}

static uint32_t age_arm64_index(const struct age_arm64_pt_config *config,
                                  uint32_t level,
                                  uint64_t virtual_address)
{
    uint32_t shift = config->page_shift +
                     (config->levels - 1U - level) * 9U;

    return (uint32_t)((virtual_address >> shift) & AGE_ARM64_INDEX_MASK);
}

static uint64_t age_arm64_page_size(const struct age_arm64_pt_config *config,
                                      uint32_t level)
{
    return 1ULL << (config->page_shift +
                    (config->levels - 1U - level) * 9U);
}

age_status_t age_arm64_pt_translate(
    const struct age_arm64_pt_config *config,
    age_phys_read_fn read,
    void *context,
    uint64_t root_physical,
    uint64_t virtual_address,
    struct age_arm64_translation *translation)
{
    uint64_t address_mask;
    uint64_t table;
    uint32_t level;

    if (age_arm64_pt_validate_config(config) != AGE_OK || !read ||
        !translation || !age_arm64_pt_is_canonical(config, virtual_address) ||
        (root_physical & ((1ULL << config->page_shift) - 1ULL)) ||
        !age_arm64_mask_from_bits(config->pa_bits, &address_mask))
        return AGE_EINVAL;
    if (root_physical > address_mask)
        return AGE_EINVAL;
    table = root_physical & address_mask;
    for (level = 0; level < config->levels; ++level) {
        uint64_t descriptor;
        uint64_t entry_physical;
        uint32_t index = age_arm64_index(config, level, virtual_address);
        age_status_t status = read(context,
                                     table + index * sizeof(uint64_t),
                                     &descriptor, sizeof(descriptor));

        if (status != AGE_OK)
            return status;
        if (!(descriptor & AGE_ARM64_DESC_VALID))
            return AGE_ENOENT;
        if (level == 0U && !(descriptor & AGE_ARM64_DESC_TABLE))
            return AGE_ECORRUPT;
        if (level < config->levels - 1U &&
            !(descriptor & AGE_ARM64_DESC_TABLE)) {
            uint64_t page_size = age_arm64_page_size(config, level);
            uint64_t page_mask = page_size - 1ULL;
            uint64_t address = descriptor & address_mask;
            uint64_t alignment_mask = page_mask &
                                      ~((1ULL << config->page_shift) - 1ULL);

            if (address & alignment_mask)
                return AGE_ECORRUPT;
            entry_physical = address & ~page_mask;
            if (entry_physical > address_mask ||
                (virtual_address & ~page_mask) > UINT64_MAX - entry_physical)
                return AGE_ECORRUPT;
            translation->physical = entry_physical |
                                    (virtual_address & page_mask);
            translation->page_size = page_size;
            translation->descriptor = descriptor;
            translation->level = level;
            translation->access = age_arm64_access(descriptor);
            return AGE_OK;
        }
        if (level == config->levels - 1U) {
            uint64_t page_mask = (1ULL << config->page_shift) - 1ULL;

            if (!(descriptor & AGE_ARM64_DESC_TABLE))
                return AGE_ECORRUPT;
            entry_physical = descriptor & address_mask & ~page_mask;
            translation->physical = entry_physical |
                                    (virtual_address & page_mask);
            translation->page_size = 1ULL << config->page_shift;
            translation->descriptor = descriptor;
            translation->level = level;
            translation->access = age_arm64_access(descriptor);
            return AGE_OK;
        }
        table = descriptor & address_mask;
        if (!table)
            return AGE_ECORRUPT;
    }
    return AGE_ECORRUPT;
}
