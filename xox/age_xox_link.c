#include "age/xox_link.h"

static uint32_t age_xox_read_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static void age_xox_write_le32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void age_xox_write_le64(uint8_t *bytes, uint64_t value)
{
    uint32_t index;

    for (index = 0; index < 8; ++index)
        bytes[index] = (uint8_t)(value >> (index * 8U));
}

static bool age_xox_add_signed(uintptr_t base, int64_t addend,
                                 uintptr_t *result)
{
    uint64_t magnitude;

    if (!result)
        return false;
    if (addend >= 0) {
        if ((uint64_t)addend > UINTPTR_MAX - base)
            return false;
        *result = base + (uintptr_t)addend;
        return true;
    }
    magnitude = (uint64_t)(-(addend + 1)) + 1U;
    if (magnitude > base)
        return false;
    *result = base - (uintptr_t)magnitude;
    return true;
}

static age_status_t age_xox_section(
    const struct age_xox_image_view *image,
    const struct age_xox_link_layout *layout,
    uint32_t section,
    uint8_t **base_out,
    uint64_t *size_out)
{
    void *base;
    uint64_t size;

    switch (section) {
    case AGE_XOX_SECTION_TEXT:
        base = layout->text;
        size = image->header->text_size;
        break;
    case AGE_XOX_SECTION_RODATA:
        base = layout->rodata;
        size = image->header->rodata_size;
        break;
    case AGE_XOX_SECTION_DATA:
        base = layout->data;
        size = image->header->data_size + image->header->bss_size;
        break;
    default:
        return AGE_ECORRUPT;
    }
    if (!base || !size)
        return AGE_ECORRUPT;
    *base_out = base;
    *size_out = size;
    return AGE_OK;
}

static age_status_t age_xox_symbol_value(
    const struct age_xox_image_view *image,
    const struct age_xox_link_layout *layout,
    const struct age_xox_relocation_record *relocation,
    age_xox_symbol_resolver resolver,
    void *resolver_context,
    uintptr_t *value_out)
{
    if (relocation->symbol_kind == AGE_XOX_SYMBOL_SECTION) {
        uint8_t *base;
        uint64_t size;
        age_status_t status = age_xox_section(
            image, layout, relocation->symbol_index, &base, &size);

        (void)size;
        if (status != AGE_OK)
            return status;
        *value_out = (uintptr_t)base;
        return AGE_OK;
    }
    if (!resolver)
        return AGE_ENOTSUP;
    return resolver(resolver_context, relocation->symbol_kind,
                    relocation->symbol_index, value_out);
}

static age_status_t age_xox_patch_branch26(uint8_t *target,
                                                uintptr_t symbol,
                                                uint32_t opcode)
{
    uintptr_t place = (uintptr_t)target;
    int64_t delta;
    uint32_t instruction;

    if (symbol >= place) {
        uint64_t distance = symbol - place;

        if (distance > 0x07fffffcULL)
            return AGE_ECORRUPT;
        delta = (int64_t)distance;
    } else {
        uint64_t distance = place - symbol;

        if (distance > 0x08000000ULL)
            return AGE_ECORRUPT;
        delta = -(int64_t)distance;
    }
    if (delta & 3)
        return AGE_ECORRUPT;
    instruction = age_xox_read_le32(target);
    if ((instruction & 0xfc000000U) != opcode)
        return AGE_ECORRUPT;
    instruction = opcode | ((uint32_t)(delta >> 2) & 0x03ffffffU);
    age_xox_write_le32(target, instruction);
    return AGE_OK;
}

static age_status_t age_xox_patch_adrp(uint8_t *target,
                                           uintptr_t symbol)
{
    uintptr_t place_page = (uintptr_t)target & ~(uintptr_t)0xfffU;
    uintptr_t symbol_page = symbol & ~(uintptr_t)0xfffU;
    int64_t pages;
    uint32_t instruction;
    uint32_t encoded;

    if (symbol_page >= place_page) {
        uint64_t delta = (symbol_page - place_page) >> 12;

        if (delta > 0x0fffffU)
            return AGE_ECORRUPT;
        pages = (int64_t)delta;
    } else {
        uint64_t delta = (place_page - symbol_page) >> 12;

        if (delta > 0x100000U)
            return AGE_ECORRUPT;
        pages = -(int64_t)delta;
    }
    instruction = age_xox_read_le32(target);
    if ((instruction & 0x9f000000U) != 0x90000000U)
        return AGE_ECORRUPT;
    encoded = (uint32_t)pages & 0x001fffffU;
    instruction &= ~((3U << 29) | (0x7ffffU << 5));
    instruction |= (encoded & 3U) << 29;
    instruction |= ((encoded >> 2) & 0x7ffffU) << 5;
    age_xox_write_le32(target, instruction);
    return AGE_OK;
}

static age_status_t age_xox_patch_add_lo12(uint8_t *target,
                                                uintptr_t symbol)
{
    uint32_t instruction = age_xox_read_le32(target);

    if ((instruction & 0x7f000000U) != 0x11000000U ||
        (instruction & (1U << 22)))
        return AGE_ECORRUPT;
    instruction &= ~(0xfffU << 10);
    instruction |= ((uint32_t)symbol & 0xfffU) << 10;
    age_xox_write_le32(target, instruction);
    return AGE_OK;
}

static age_status_t age_xox_patch_ldst_lo12(uint8_t *target,
                                                 uintptr_t symbol,
                                                 uint32_t scale)
{
    uint32_t instruction = age_xox_read_le32(target);
    uint32_t low = (uint32_t)symbol & 0xfffU;

    if ((instruction & 0x3b000000U) != 0x39000000U || scale > 4 ||
        (low & ((1U << scale) - 1U)))
        return AGE_ECORRUPT;
    instruction &= ~(0xfffU << 10);
    instruction |= (low >> scale) << 10;
    age_xox_write_le32(target, instruction);
    return AGE_OK;
}

static age_status_t age_xox_apply_one(
    const struct age_xox_image_view *image,
    const struct age_xox_link_layout *layout,
    const struct age_xox_relocation_record *relocation,
    age_xox_symbol_resolver resolver,
    void *resolver_context)
{
    uint8_t *section_base;
    uint64_t section_size;
    uint8_t *target;
    uintptr_t symbol;
    uintptr_t value;
    age_status_t status;

    status = age_xox_section(image, layout, relocation->target_section,
                               &section_base, &section_size);
    if (status != AGE_OK)
        return status;
    target = section_base + relocation->offset;
    status = age_xox_symbol_value(image, layout, relocation, resolver,
                                    resolver_context, &symbol);
    if (status != AGE_OK)
        return status;
    if (!age_xox_add_signed(symbol, relocation->addend, &value))
        return AGE_ECORRUPT;
    (void)section_size;
    switch (relocation->type) {
    case AGE_XOX_RELOC_ABS64:
        age_xox_write_le64(target, (uint64_t)value);
        return AGE_OK;
    case AGE_XOX_RELOC_PREL32: {
        uintptr_t place = (uintptr_t)target;
        int64_t delta;

        if (value >= place) {
            uint64_t distance = value - place;

            if (distance > INT32_MAX)
                return AGE_ECORRUPT;
            delta = (int64_t)distance;
        } else {
            uint64_t distance = place - value;

            if (distance > 0x80000000ULL)
                return AGE_ECORRUPT;
            delta = -(int64_t)distance;
        }
        age_xox_write_le32(target, (uint32_t)(int32_t)delta);
        return AGE_OK;
    }
    case AGE_XOX_RELOC_CALL26:
        return age_xox_patch_branch26(target, value, 0x94000000U);
    case AGE_XOX_RELOC_JUMP26:
        return age_xox_patch_branch26(target, value, 0x14000000U);
    case AGE_XOX_RELOC_ADR_PREL_PG_HI21:
        return age_xox_patch_adrp(target, value);
    case AGE_XOX_RELOC_ADD_ABS_LO12_NC:
        return age_xox_patch_add_lo12(target, value);
    case AGE_XOX_RELOC_LDST8_ABS_LO12_NC:
        return age_xox_patch_ldst_lo12(target, value, 0);
    case AGE_XOX_RELOC_LDST16_ABS_LO12_NC:
        return age_xox_patch_ldst_lo12(target, value, 1);
    case AGE_XOX_RELOC_LDST32_ABS_LO12_NC:
        return age_xox_patch_ldst_lo12(target, value, 2);
    case AGE_XOX_RELOC_LDST64_ABS_LO12_NC:
        return age_xox_patch_ldst_lo12(target, value, 3);
    case AGE_XOX_RELOC_LDST128_ABS_LO12_NC:
        return age_xox_patch_ldst_lo12(target, value, 4);
    default:
        return AGE_ECORRUPT;
    }
}

age_status_t age_xox_apply_relocations(
    const struct age_xox_image_view *image,
    const struct age_xox_link_layout *layout,
    age_xox_symbol_resolver resolver,
    void *resolver_context)
{
    uint32_t index;

    if (!image || !image->header || !layout ||
        (image->header->relocation_count && !image->relocations))
        return AGE_EINVAL;
    for (index = 0; index < image->header->relocation_count; ++index) {
        age_status_t status = age_xox_apply_one(
            image, layout, &image->relocations[index], resolver,
            resolver_context);

        if (status != AGE_OK)
            return status;
    }
    return AGE_OK;
}
