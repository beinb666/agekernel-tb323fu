#ifndef AGE_BOOT_COMMON_H
#define AGE_BOOT_COMMON_H

#include <stddef.h>
#include <stdint.h>

#define AGE_ARM64_IMAGE_HEADER_SIZE 64U
#define AGE_ARM64_IMAGE_MAGIC 0x644d5241U
#define AGE_PE_SIGNATURE 0x00004550U
#define AGE_PE_MACHINE_ARM64 0xaa64U
#define AGE_PE32_PLUS_MAGIC 0x020bU

typedef uint64_t age_alias_u64 __attribute__((may_alias));

static inline uint16_t age_load_le16(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static inline uint32_t age_load_le32(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

static inline uint64_t age_load_le64(const uint8_t *data)
{
    uint64_t value = 0;
    unsigned int index;

    for (index = 0; index < sizeof(value); ++index)
        value |= (uint64_t)data[index] << (index * 8U);
    return value;
}

static inline void age_copy_bytes(void *destination, const void *source, size_t size)
{
    uint8_t *destination_bytes = destination;
    const uint8_t *source_bytes = source;

    if ((((uintptr_t)destination_bytes | (uintptr_t)source_bytes) & 7U) == 0U) {
        age_alias_u64 *destination_words = (age_alias_u64 *)destination_bytes;
        const age_alias_u64 *source_words =
            (const age_alias_u64 *)source_bytes;

        while (size >= 64U) {
            destination_words[0] = source_words[0];
            destination_words[1] = source_words[1];
            destination_words[2] = source_words[2];
            destination_words[3] = source_words[3];
            destination_words[4] = source_words[4];
            destination_words[5] = source_words[5];
            destination_words[6] = source_words[6];
            destination_words[7] = source_words[7];
            destination_words += 8;
            source_words += 8;
            size -= 64U;
        }
        while (size >= sizeof(*destination_words)) {
            *destination_words++ = *source_words++;
            size -= sizeof(*destination_words);
        }
        destination_bytes = (uint8_t *)destination_words;
        source_bytes = (const uint8_t *)source_words;
    }

    while (size-- > 0U)
        *destination_bytes++ = *source_bytes++;
}

static inline void age_zero_bytes(void *destination, size_t size)
{
    uint8_t *bytes = destination;

    while (size-- > 0U)
        *bytes++ = 0U;
}

static inline void age_move_bytes(void *destination, const void *source,
                                    size_t size)
{
    uint8_t *destination_bytes = destination;
    const uint8_t *source_bytes = source;
    uintptr_t destination_address = (uintptr_t)destination_bytes;
    uintptr_t source_address = (uintptr_t)source_bytes;

    if (destination_address <= source_address ||
        destination_address - source_address >= size) {
        age_copy_bytes(destination, source, size);
        return;
    }
    while (size > 0U) {
        --size;
        destination_bytes[size] = source_bytes[size];
    }
}


static inline int age_range_end(uint64_t start, uint64_t size, uint64_t *end)
{
    if (end == NULL || size > UINT64_MAX - start)
        return -1;
    *end = start + size;
    return 0;
}

static inline int age_address_in_range(uint64_t address, uint64_t start,
                                         uint64_t size)
{
    uint64_t end;

    return age_range_end(start, size, &end) != 0 ||
           (address >= start && address < end);
}

static inline int age_ranges_overlap(uint64_t first_start, uint64_t first_size,
                                       uint64_t second_start, uint64_t second_size)
{
    uint64_t first_end;
    uint64_t second_end;

    if (first_size == 0U || second_size == 0U)
        return 0;
    if (age_range_end(first_start, first_size, &first_end) != 0 ||
        age_range_end(second_start, second_size, &second_end) != 0)
        return 1;
    return first_start < second_end && second_start < first_end;
}

static inline int age_valid_dtb_address(uint64_t address)
{
    return address != 0U && (address & 7U) == 0U;
}

static inline int age_arm64_image_entry_offset(const uint8_t *image,
                                                 size_t size,
                                                 uint64_t *entry_offset)
{
    if (image == NULL || entry_offset == NULL ||
        size < AGE_ARM64_IMAGE_HEADER_SIZE ||
        age_load_le32(image + 56U) != AGE_ARM64_IMAGE_MAGIC)
        return -1;

    /* The ARM64 Image entry is the first instruction; text_offset is a load hint. */
    *entry_offset = 0U;
    return 0;
}

static inline int age_pe_arm64_entry_offset(const uint8_t *image, size_t size,
                                              uint64_t *entry_offset)
{
    uint32_t pe_offset;
    size_t optional_header_offset;
    uint16_t optional_header_size;
    uint32_t entry;

    if (image == NULL || entry_offset == NULL || size < 0x40U ||
        image[0] != 'M' || image[1] != 'Z')
        return -1;

    pe_offset = age_load_le32(image + 0x3cU);
    if ((size_t)pe_offset > size - 24U ||
        age_load_le32(image + pe_offset) != AGE_PE_SIGNATURE ||
        age_load_le16(image + pe_offset + 4U) != AGE_PE_MACHINE_ARM64)
        return -1;

    optional_header_size = age_load_le16(image + pe_offset + 20U);
    optional_header_offset = (size_t)pe_offset + 24U;
    if (optional_header_size < 20U || optional_header_offset > size ||
        optional_header_size > size - optional_header_offset ||
        age_load_le16(image + optional_header_offset) != AGE_PE32_PLUS_MAGIC)
        return -1;

    entry = age_load_le32(image + optional_header_offset + 16U);
    if ((size_t)entry >= size)
        return -1;
    *entry_offset = entry;
    return 0;
}

static inline int age_kernel_entry_offset(const uint8_t *image, size_t size,
                                            uint64_t *entry_offset)
{
    if (age_arm64_image_entry_offset(image, size, entry_offset) == 0)
        return 0;
    return age_pe_arm64_entry_offset(image, size, entry_offset);
}

static inline int age_kernel_memory_size(const uint8_t *image, size_t size,
                                           uint64_t *memory_size)
{
    uint64_t declared_size;

    if (image == NULL || memory_size == NULL ||
        size < AGE_ARM64_IMAGE_HEADER_SIZE)
        return -1;
    if (age_load_le32(image + 56U) != AGE_ARM64_IMAGE_MAGIC) {
        uint64_t entry_offset;

        if (age_pe_arm64_entry_offset(image, size, &entry_offset) != 0)
            return -1;
        *memory_size = size;
        return 0;
    }
    declared_size = age_load_le64(image + 16U);
    if (declared_size != 0U &&
        declared_size < AGE_ARM64_IMAGE_HEADER_SIZE)
        return -1;
    *memory_size = declared_size > size ? declared_size : size;
    return 0;
}

static inline int age_sync_instruction_range(uint64_t start, size_t size)
{
    uint64_t ctr;
    uint64_t data_line_size;
    uint64_t instruction_line_size;
    uint64_t end;
    uint64_t address;

    if (size == 0U)
        return 0;
    if (age_range_end(start, size, &end) != 0)
        return -1;

    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    data_line_size = 4ULL << ((ctr >> 16) & 0xfU);
    instruction_line_size = 4ULL << (ctr & 0xfU);

    address = start & ~(data_line_size - 1U);
    while (address < end) {
        __asm__ volatile("dc cvac, %0" : : "r"(address) : "memory");
        if (address > UINT64_MAX - data_line_size)
            break;
        address += data_line_size;
    }
    __asm__ volatile("dsb sy" : : : "memory");

    address = start & ~(instruction_line_size - 1U);
    while (address < end) {
        __asm__ volatile("ic ivau, %0" : : "r"(address) : "memory");
        if (address > UINT64_MAX - instruction_line_size)
            break;
        address += instruction_line_size;
    }
    __asm__ volatile("dsb ish\nisb" : : : "memory");
    return 0;
}

static inline int age_clean_data_range(uint64_t start, size_t size)
{
    uint64_t ctr;
    uint64_t line_size;
    uint64_t end;
    uint64_t address;

    if (size == 0U)
        return 0;
    if (age_range_end(start, size, &end) != 0)
        return -1;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    line_size = 4ULL << ((ctr >> 16) & 0xfU);
    address = start & ~(line_size - 1U);
    while (address < end) {
        __asm__ volatile("dc cvac, %0" : : "r"(address) : "memory");
        if (address > UINT64_MAX - line_size)
            break;
        address += line_size;
    }
    __asm__ volatile("dsb sy" : : : "memory");
    return 0;
}

static inline int age_invalidate_data_range(uint64_t start, size_t size)
{
    uint64_t ctr;
    uint64_t line_size;
    uint64_t end;
    uint64_t address;

    if (size == 0U)
        return 0;
    if (age_range_end(start, size, &end) != 0)
        return -1;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    line_size = 4ULL << ((ctr >> 16) & 0xfU);
    address = start & ~(line_size - 1U);
    while (address < end) {
        __asm__ volatile("dc ivac, %0" : : "r"(address) : "memory");
        if (address > UINT64_MAX - line_size)
            break;
        address += line_size;
    }
    __asm__ volatile("dsb sy" : : : "memory");
    return 0;
}

#endif
