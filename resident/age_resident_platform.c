#include "age/platform.h"
#include "include/age_config.h"
#include "include/age_fdt.h"

#define AGE_PLATFORM_FDT_DEPTH 32U
#define AGE_PLATFORM_GIC_MAX_SIZE (64ULL * 1024ULL * 1024ULL)

struct age_platform_node {
    uint32_t parent_address_cells;
    uint32_t parent_size_cells;
    uint32_t address_cells;
    uint32_t size_cells;
    const uint8_t *ranges;
    uint32_t ranges_size;
    bool ranges_present;
    const uint8_t *compatible;
    uint32_t compatible_size;
    const uint8_t *reg;
    uint32_t reg_size;
    const uint8_t *interrupts;
    uint32_t interrupts_size;
    const uint8_t *status;
    uint32_t status_size;
    uint64_t redistributor_stride;
};

static bool age_platform_string(const uint8_t *value,
                                  uint32_t size,
                                  const char *expected)
{
    uint32_t offset = 0;

    if (!value || !size || !expected)
        return false;
    while (offset < size) {
        uint32_t length = 0;
        size_t index = 0;

        while (offset + length < size && value[offset + length])
            ++length;
        if (offset + length == size)
            return false;
        while (index < length && expected[index] &&
               value[offset + index] == (uint8_t)expected[index])
            ++index;
        if (index == length && expected[index] == '\0')
            return true;
        offset += length + 1U;
    }
    return false;
}

static bool age_platform_node_enabled(const struct age_platform_node *node)
{
    return !node->status ||
           age_platform_string(node->status, node->status_size, "okay") ||
           age_platform_string(node->status, node->status_size, "ok");
}

static bool age_platform_cells(const uint8_t *value,
                                 uint32_t cells,
                                 uint64_t *result)
{
    if (!value || !result || !cells || cells > 2U)
        return false;
    *result = cells == 1U ? age_fdt_be32(value)
                          : age_fdt_be64(value);
    return true;
}

static bool age_platform_translate(
    const struct age_platform_node *nodes,
    uint32_t parent_index,
    uint64_t *address)
{
    uint32_t index = parent_index + 1U;

    while (index > 0U) {
        const struct age_platform_node *bus = &nodes[index - 1U];
        uint32_t entry_cells;
        uint32_t entry_size;
        uint32_t offset;
        bool matched = false;

        --index;
        if (!bus->ranges_present || !bus->ranges_size)
            continue;
        if (!bus->address_cells || bus->address_cells > 2U ||
            !bus->parent_address_cells ||
            bus->parent_address_cells > 2U || !bus->size_cells ||
            bus->size_cells > 2U)
            return false;
        entry_cells = bus->address_cells + bus->parent_address_cells +
                      bus->size_cells;
        entry_size = entry_cells * sizeof(uint32_t);
        if (!entry_size || bus->ranges_size % entry_size)
            return false;
        for (offset = 0; offset < bus->ranges_size; offset += entry_size) {
            const uint8_t *entry = bus->ranges + offset;
            uint64_t child;
            uint64_t parent;
            uint64_t size;

            if (!age_platform_cells(entry, bus->address_cells, &child) ||
                !age_platform_cells(
                    entry + bus->address_cells * sizeof(uint32_t),
                    bus->parent_address_cells, &parent) ||
                !age_platform_cells(
                    entry + (bus->address_cells +
                             bus->parent_address_cells) * sizeof(uint32_t),
                    bus->size_cells, &size) ||
                !size || child > UINT64_MAX - size)
                return false;
            if (*address < child || *address - child >= size)
                continue;
            if (parent > UINT64_MAX - (*address - child))
                return false;
            *address = parent + (*address - child);
            matched = true;
            break;
        }
        if (!matched)
            return false;
    }
    return true;
}

static bool age_platform_gic(
    const struct age_platform_node *nodes,
    uint32_t node_index,
    struct age_platform_info *info)
{
    const struct age_platform_node *node = &nodes[node_index];
    uint32_t tuple_cells;
    uint32_t tuple_size;
    uint64_t gicd_base;
    uint64_t gicd_size;
    uint64_t gicr_base;
    uint64_t gicr_size;

    if (!age_platform_node_enabled(node) ||
        !age_platform_string(node->compatible, node->compatible_size,
                               "arm,gic-v3") ||
        !node->parent_address_cells || node->parent_address_cells > 2U ||
        !node->parent_size_cells || node->parent_size_cells > 2U)
        return false;
    tuple_cells = node->parent_address_cells + node->parent_size_cells;
    tuple_size = tuple_cells * sizeof(uint32_t);
    if (!node->reg || node->reg_size < 2U * tuple_size ||
        !age_platform_cells(node->reg, node->parent_address_cells,
                              &gicd_base) ||
        !age_platform_cells(
            node->reg + node->parent_address_cells * sizeof(uint32_t),
            node->parent_size_cells, &gicd_size) ||
        !age_platform_cells(node->reg + tuple_size,
                              node->parent_address_cells, &gicr_base) ||
        !age_platform_cells(
            node->reg + tuple_size +
                node->parent_address_cells * sizeof(uint32_t),
            node->parent_size_cells, &gicr_size))
        return false;
    if (node_index &&
        (!age_platform_translate(nodes, node_index - 1U, &gicd_base) ||
         !age_platform_translate(nodes, node_index - 1U, &gicr_base)))
        return false;
    info->gicd_base = gicd_base;
    info->gicd_size = gicd_size;
    info->gicr_base = gicr_base;
    info->gicr_size = gicr_size;
    info->gicr_stride = node->redistributor_stride;
    return true;
}

static bool age_platform_timer(const struct age_platform_node *node,
                                 struct age_platform_info *info)
{
    uint32_t interrupt_type;
    uint32_t interrupt_number;

    if (!age_platform_node_enabled(node) ||
        !age_platform_string(node->compatible, node->compatible_size,
                               "arm,armv8-timer") ||
        !node->interrupts || node->interrupts_size < 6U * sizeof(uint32_t) ||
        node->interrupts_size % (3U * sizeof(uint32_t)))
        return false;
    interrupt_type = age_fdt_be32(node->interrupts + 3U * sizeof(uint32_t));
    interrupt_number = age_fdt_be32(node->interrupts + 4U * sizeof(uint32_t));
    if (interrupt_type != 1U || interrupt_number >= 16U)
        return false;
    info->timer_intid = 16U + interrupt_number;
    info->timer_flags =
        age_fdt_be32(node->interrupts + 5U * sizeof(uint32_t));
    return true;
}

static bool age_platform_range_valid(uint64_t address, uint64_t size)
{
    uint64_t end;

    if (!size || size > AGE_PLATFORM_GIC_MAX_SIZE ||
        address > UINT64_MAX - size)
        return false;
    end = address + size;
    if (address < AGE_LOAD_ADDR + AGE_STAGE_SIZE &&
        end > AGE_LOAD_ADDR)
        return false;
    if (address < AGE_MODULE_HEAP_END && end > AGE_MODULE_HEAP_ADDR)
        return false;
    return true;
}

age_status_t age_platform_discover(const void *dtb,
                                       size_t dtb_capacity,
                                       struct age_platform_info *info)
{
    struct age_platform_node nodes[AGE_PLATFORM_FDT_DEPTH];
    struct age_fdt_view view;
    const uint8_t *bytes;
    const uint8_t *strings;
    uint32_t structure_end;
    uint32_t cursor;
    uint32_t depth = 0;
    bool have_gic = false;
    bool have_timer = false;
    bool saw_end = false;
    uint32_t index;

    if (!dtb || !info ||
        age_fdt_view_init(dtb, dtb_capacity, &view) != 0)
        return AGE_EINVAL;
    for (index = 0; index < AGE_PLATFORM_FDT_DEPTH; ++index)
        nodes[index] = (struct age_platform_node){0};
    *info = (struct age_platform_info){0};
    bytes = view.bytes;
    strings = bytes + view.strings_offset;
    cursor = view.structure_offset;
    structure_end = view.structure_offset + view.structure_size;
    if (view.structure_size < sizeof(uint32_t))
        return AGE_ECORRUPT;
    while (cursor <= structure_end - sizeof(uint32_t)) {
        uint32_t token = age_fdt_be32(bytes + cursor);

        cursor += sizeof(uint32_t);
        if (token == AGE_FDT_BEGIN_NODE) {
            struct age_platform_node *node;

            if (depth == AGE_PLATFORM_FDT_DEPTH)
                return AGE_ENOSPC;
            while (cursor < structure_end && bytes[cursor])
                ++cursor;
            if (cursor == structure_end)
                return AGE_ECORRUPT;
            node = &nodes[depth];
            *node = (struct age_platform_node){0};
            if (!depth) {
                node->parent_address_cells = 2U;
                node->parent_size_cells = 1U;
                node->address_cells = 2U;
                node->size_cells = 1U;
            } else {
                const struct age_platform_node *parent = &nodes[depth - 1U];

                node->parent_address_cells = parent->address_cells;
                node->parent_size_cells = parent->size_cells;
                node->address_cells = parent->address_cells;
                node->size_cells = parent->size_cells;
            }
            ++depth;
            cursor = (cursor + 4U) & ~3U;
            if (cursor > structure_end)
                return AGE_ECORRUPT;
        } else if (token == AGE_FDT_END_NODE) {
            struct age_platform_node *node;

            if (!depth)
                return AGE_ECORRUPT;
            node = &nodes[depth - 1U];
            if (!have_gic && age_platform_gic(nodes, depth - 1U, info))
                have_gic = true;
            if (!have_timer && age_platform_timer(node, info))
                have_timer = true;
            --depth;
        } else if (token == AGE_FDT_PROP) {
            struct age_platform_node *node;
            uint32_t length;
            uint32_t name_offset;
            const uint8_t *name;
            const uint8_t *value;
            size_t name_available;

            if (!depth || cursor > structure_end - 2U * sizeof(uint32_t))
                return AGE_ECORRUPT;
            length = age_fdt_be32(bytes + cursor);
            name_offset = age_fdt_be32(bytes + cursor + sizeof(uint32_t));
            cursor += 2U * sizeof(uint32_t);
            if (length > structure_end - cursor ||
                name_offset >= view.strings_size)
                return AGE_ECORRUPT;
            node = &nodes[depth - 1U];
            name = strings + name_offset;
            name_available = view.strings_size - name_offset;
            value = bytes + cursor;
            if (age_fdt_string_equal(name, name_available,
                                       "#address-cells") && length == 4U) {
                node->address_cells = age_fdt_be32(value);
            } else if (age_fdt_string_equal(name, name_available,
                                              "#size-cells") && length == 4U) {
                node->size_cells = age_fdt_be32(value);
            } else if (age_fdt_string_equal(name, name_available,
                                              "ranges")) {
                node->ranges = value;
                node->ranges_size = length;
                node->ranges_present = true;
            } else if (age_fdt_string_equal(name, name_available,
                                              "compatible")) {
                node->compatible = value;
                node->compatible_size = length;
            } else if (age_fdt_string_equal(name, name_available, "reg")) {
                node->reg = value;
                node->reg_size = length;
            } else if (age_fdt_string_equal(name, name_available,
                                              "interrupts")) {
                node->interrupts = value;
                node->interrupts_size = length;
            } else if (age_fdt_string_equal(name, name_available,
                                              "status")) {
                node->status = value;
                node->status_size = length;
            } else if (age_fdt_string_equal(
                           name, name_available, "redistributor-stride") &&
                       (length == 4U || length == 8U)) {
                node->redistributor_stride = length == 4U
                    ? age_fdt_be32(value)
                    : age_fdt_be64(value);
            }
            cursor = (cursor + length + 3U) & ~3U;
            if (cursor > structure_end)
                return AGE_ECORRUPT;
        } else if (token == AGE_FDT_NOP) {
            continue;
        } else if (token == AGE_FDT_END) {
            if (depth)
                return AGE_ECORRUPT;
            saw_end = true;
            break;
        } else {
            return AGE_ECORRUPT;
        }
    }
    if (!saw_end || !have_gic || !have_timer ||
        !age_platform_range_valid(info->gicd_base, info->gicd_size) ||
        !age_platform_range_valid(info->gicr_base, info->gicr_size) ||
        (info->gicd_base < info->gicr_base + info->gicr_size &&
         info->gicr_base < info->gicd_base + info->gicd_size) ||
        info->gicd_size < 0x10000U || info->gicr_size < 0x20000U ||
        (info->gicr_stride &&
         (info->gicr_stride < 0x20000U ||
          info->gicr_stride > info->gicr_size ||
          (info->gicr_stride & 0xffffU))) ||
        info->timer_intid < 16U ||
        info->timer_intid >= 32U ||
        (info->timer_flags & 0xfU) == 1U ||
        (info->timer_flags & 0xfU) == 2U)
        return AGE_ENOTSUP;
    return AGE_OK;
}
