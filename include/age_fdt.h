#ifndef AGE_FDT_H
#define AGE_FDT_H

#include <stddef.h>
#include <stdint.h>

#define AGE_FDT_MAGIC 0xd00dfeedU
#define AGE_FDT_HEADER_SIZE 40U
#define AGE_FDT_RESERVE_ENTRY_SIZE 16U
#define AGE_FDT_BEGIN_NODE 1U
#define AGE_FDT_END_NODE 2U
#define AGE_FDT_PROP 3U
#define AGE_FDT_NOP 4U
#define AGE_FDT_END 9U

struct age_fdt_view {
    const uint8_t *bytes;
    uint32_t total_size;
    uint32_t structure_offset;
    uint32_t structure_size;
    uint32_t strings_offset;
    uint32_t strings_size;
    uint32_t reserve_offset;
};

static inline uint32_t age_fdt_be32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static inline uint64_t age_fdt_be64(const uint8_t *data)
{
    return ((uint64_t)age_fdt_be32(data) << 32) |
           age_fdt_be32(data + 4U);
}

static inline void age_fdt_store_be32(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)(value >> 24);
    data[1] = (uint8_t)(value >> 16);
    data[2] = (uint8_t)(value >> 8);
    data[3] = (uint8_t)value;
}

static inline void age_fdt_store_be64(uint8_t *data, uint64_t value)
{
    age_fdt_store_be32(data, (uint32_t)(value >> 32));
    age_fdt_store_be32(data + 4U, (uint32_t)value);
}

static inline int age_fdt_string_equal(const uint8_t *string,
                                         size_t available,
                                         const char *expected)
{
    size_t index = 0;

    while (index < available && expected[index] != '\0' &&
           string[index] == (uint8_t)expected[index])
        ++index;
    return index < available && string[index] == 0U &&
           expected[index] == '\0';
}

static inline int age_fdt_view_init(const void *blob, size_t limit,
                                      struct age_fdt_view *view)
{
    const uint8_t *bytes = blob;
    uint32_t total_size;
    uint32_t structure_offset;
    uint32_t structure_size;
    uint32_t strings_offset;
    uint32_t strings_size;
    uint32_t reserve_offset;

    if (!blob || !view || limit < AGE_FDT_HEADER_SIZE ||
        age_fdt_be32(bytes) != AGE_FDT_MAGIC)
        return -1;

    total_size = age_fdt_be32(bytes + 4U);
    structure_offset = age_fdt_be32(bytes + 8U);
    strings_offset = age_fdt_be32(bytes + 12U);
    reserve_offset = age_fdt_be32(bytes + 16U);
    strings_size = age_fdt_be32(bytes + 32U);
    structure_size = age_fdt_be32(bytes + 36U);

    if (total_size < AGE_FDT_HEADER_SIZE || total_size > limit ||
        reserve_offset < AGE_FDT_HEADER_SIZE || reserve_offset % 8U ||
        reserve_offset > total_size - AGE_FDT_RESERVE_ENTRY_SIZE ||
        structure_offset > total_size || structure_offset % 4U ||
        structure_offset < reserve_offset + AGE_FDT_RESERVE_ENTRY_SIZE ||
        structure_size > total_size - structure_offset ||
        strings_offset < structure_offset || strings_offset > total_size ||
        structure_size > strings_offset - structure_offset ||
        strings_size > total_size - strings_offset)
        return -1;

    view->bytes = bytes;
    view->total_size = total_size;
    view->structure_offset = structure_offset;
    view->structure_size = structure_size;
    view->strings_offset = strings_offset;
    view->strings_size = strings_size;
    view->reserve_offset = reserve_offset;
    return 0;
}

static inline int age_fdt_property_address(const uint8_t *value,
                                             uint32_t length,
                                             uint64_t *address)
{
    if (!value || !address)
        return -1;
    if (length == 4U) {
        *address = age_fdt_be32(value);
        return 0;
    }
    if (length == 8U) {
        *address = age_fdt_be64(value);
        return 0;
    }
    return -1;
}

static inline int age_fdt_find_initrd(const void *blob, size_t limit,
                                        uint64_t *start, uint64_t *end,
                                        int *present)
{
    struct age_fdt_view view;
    const uint8_t *bytes;
    const uint8_t *strings;
    uint32_t cursor;
    uint32_t structure_end;
    unsigned int depth = 0;
    unsigned int chosen_depth = 0;
    int have_start = 0;
    int have_end = 0;
    int saw_end = 0;

    if (!start || !end || !present ||
        age_fdt_view_init(blob, limit, &view) != 0)
        return -1;

    bytes = view.bytes;
    strings = bytes + view.strings_offset;
    cursor = view.structure_offset;
    structure_end = view.structure_offset + view.structure_size;
    *present = 0;

    while (cursor <= structure_end - sizeof(uint32_t)) {
        uint32_t token = age_fdt_be32(bytes + cursor);

        cursor += sizeof(uint32_t);
        if (token == AGE_FDT_BEGIN_NODE) {
            uint32_t name_start = cursor;

            while (cursor < structure_end && bytes[cursor] != 0U)
                ++cursor;
            if (cursor == structure_end)
                return -1;
            ++depth;
            if (depth == 1U && cursor != name_start)
                return -1;
            if (depth == 2U &&
                age_fdt_string_equal(bytes + name_start,
                                       cursor - name_start + 1U, "chosen"))
                chosen_depth = depth;
            cursor = (cursor + 4U) & ~3U;
            if (cursor > structure_end)
                return -1;
        } else if (token == AGE_FDT_END_NODE) {
            if (depth == 0U)
                return -1;
            if (chosen_depth == depth)
                chosen_depth = 0U;
            --depth;
        } else if (token == AGE_FDT_PROP) {
            uint32_t length;
            uint32_t name_offset;
            uint32_t value_offset;
            const uint8_t *name;
            size_t name_available;

            if (cursor > structure_end - 2U * sizeof(uint32_t))
                return -1;
            length = age_fdt_be32(bytes + cursor);
            name_offset = age_fdt_be32(bytes + cursor + 4U);
            cursor += 2U * sizeof(uint32_t);
            value_offset = cursor;
            if (length > structure_end - cursor ||
                name_offset >= view.strings_size)
                return -1;
            name = strings + name_offset;
            name_available = view.strings_size - name_offset;

            if (chosen_depth != 0U && depth == chosen_depth) {
                if (age_fdt_string_equal(name, name_available,
                                           "linux,initrd-start")) {
                    if (have_start ||
                        age_fdt_property_address(bytes + value_offset,
                                                   length, start) != 0)
                        return -1;
                    have_start = 1;
                } else if (age_fdt_string_equal(name, name_available,
                                                  "linux,initrd-end")) {
                    if (have_end ||
                        age_fdt_property_address(bytes + value_offset,
                                                   length, end) != 0)
                        return -1;
                    have_end = 1;
                }
            }
            cursor = (cursor + length + 3U) & ~3U;
            if (cursor > structure_end)
                return -1;
        } else if (token == AGE_FDT_NOP) {
            continue;
        } else if (token == AGE_FDT_END) {
            if (depth != 0U)
                return -1;
            saw_end = 1;
            break;
        } else {
            return -1;
        }
    }

    if (!saw_end || have_start != have_end ||
        (have_start && *end <= *start))
        return -1;
    *present = have_start;
    return 0;
}

static inline void age_fdt_move(uint8_t *destination,
                                  const uint8_t *source,
                                  size_t size)
{
    uintptr_t destination_address = (uintptr_t)destination;
    uintptr_t source_address = (uintptr_t)source;

    if (destination_address <= source_address ||
        destination_address - source_address >= size) {
        size_t index;

        for (index = 0; index < size; ++index)
            destination[index] = source[index];
        return;
    }
    while (size > 0U) {
        --size;
        destination[size] = source[size];
    }
}

static inline int age_fdt_copy_add_memreserve(
    void *destination,
    size_t capacity,
    const void *source,
    uint64_t reserve_address,
    uint64_t reserve_size,
    size_t *size_out)
{
    struct age_fdt_view view;
    const uint8_t *source_bytes;
    uint8_t *bytes = destination;
    uint32_t total_size;
    uint32_t structure_offset;
    uint32_t strings_offset;
    uint32_t reserve_offset;
    uint32_t cursor;
    uint64_t reserve_end;

    if (!destination || !source || !size_out || !reserve_size ||
        reserve_address > UINT64_MAX - reserve_size ||
        age_fdt_view_init(source, capacity, &view) != 0)
        return -1;
    source_bytes = view.bytes;
    total_size = view.total_size;
    structure_offset = view.structure_offset;
    strings_offset = view.strings_offset;
    reserve_offset = view.reserve_offset;
    age_fdt_move(bytes, source_bytes, total_size);
    reserve_end = reserve_address + reserve_size;
    cursor = reserve_offset;
    while (cursor <= structure_offset - AGE_FDT_RESERVE_ENTRY_SIZE) {
        uint64_t address = age_fdt_be64(bytes + cursor);
        uint64_t size = age_fdt_be64(bytes + cursor + 8U);
        uint64_t end;

        if (!address && !size)
            break;
        if (!size || address > UINT64_MAX - size)
            return -1;
        end = address + size;
        if (address == reserve_address && end == reserve_end) {
            *size_out = total_size;
            return 0;
        }
        if (address < reserve_end && reserve_address < end)
            return -1;
        cursor += AGE_FDT_RESERVE_ENTRY_SIZE;
    }
    if (cursor > structure_offset - AGE_FDT_RESERVE_ENTRY_SIZE)
        return -1;
    if (cursor + 2U * AGE_FDT_RESERVE_ENTRY_SIZE > structure_offset) {
        if (total_size > capacity - AGE_FDT_RESERVE_ENTRY_SIZE ||
            structure_offset > UINT32_MAX - AGE_FDT_RESERVE_ENTRY_SIZE ||
            strings_offset > UINT32_MAX - AGE_FDT_RESERVE_ENTRY_SIZE)
            return -1;
        age_fdt_move(bytes + structure_offset +
                           AGE_FDT_RESERVE_ENTRY_SIZE,
                       bytes + structure_offset,
                       total_size - structure_offset);
        structure_offset += AGE_FDT_RESERVE_ENTRY_SIZE;
        strings_offset += AGE_FDT_RESERVE_ENTRY_SIZE;
        total_size += AGE_FDT_RESERVE_ENTRY_SIZE;
        age_fdt_store_be32(bytes + 4U, total_size);
        age_fdt_store_be32(bytes + 8U, structure_offset);
        age_fdt_store_be32(bytes + 12U, strings_offset);
    }
    age_fdt_store_be64(bytes + cursor, reserve_address);
    age_fdt_store_be64(bytes + cursor + 8U, reserve_size);
    age_fdt_store_be64(bytes + cursor + AGE_FDT_RESERVE_ENTRY_SIZE, 0);
    age_fdt_store_be64(bytes + cursor + AGE_FDT_RESERVE_ENTRY_SIZE + 8U,
                         0);
    *size_out = total_size;
    return 0;
}

static inline int age_fdt_name_prefix(const uint8_t *name,
                                        size_t available,
                                        const char *prefix)
{
    size_t index = 0;

    if (!name || !prefix)
        return 0;
    while (prefix[index] != '\0') {
        if (index >= available || name[index] != (uint8_t)prefix[index])
            return 0;
        ++index;
    }
    return 1;
}

static inline int age_fdt_property_string(const uint8_t *value,
                                            uint32_t length,
                                            const char *expected)
{
    size_t expected_length = 0;

    while (expected[expected_length] != '\0')
        ++expected_length;
    return length > expected_length && value[expected_length] == 0U &&
           age_fdt_string_equal(value, length, expected);
}

static inline uint64_t age_fdt_mpidr_affinity(uint64_t mpidr)
{
    return mpidr & 0xff00ffffffULL;
}

static inline int age_fdt_select_resident_cpu(void *blob,
                                                size_t limit,
                                                uint64_t boot_mpidr,
                                                uint64_t *target_mpidr)
{
    struct age_fdt_view view;
    uint8_t *bytes;
    const uint8_t *strings;
    uint32_t structure_end;
    uint32_t cursor;
    uint32_t depth = 0;
    uint32_t cpus_depth = 0;
    uint32_t cpu_depth = 0;
    uint32_t address_cells = 1;
    uint8_t *status_value = NULL;
    uint32_t status_length = 0;
    uint32_t status_name_offset = 0;
    int have_status_name = 0;
    uint64_t cpu_mpidr = 0;
    uint32_t cpu_capacity = UINT32_MAX;
    int have_reg = 0;
    int cpu_named = 0;
    int cpu_typed = 0;
    uint8_t *best_status = NULL;
    uint32_t best_status_length = 0;
    uint32_t best_node_end = 0;
    uint64_t best_mpidr = 0;
    uint32_t best_capacity = UINT32_MAX;
    int best_found = 0;

    if (!blob || !target_mpidr ||
        age_fdt_view_init(blob, limit, &view) != 0)
        return -1;
    bytes = (uint8_t *)blob;
    strings = bytes + view.strings_offset;
    structure_end = view.structure_offset + view.structure_size;
    cursor = view.structure_offset;
    while (cursor <= structure_end - sizeof(uint32_t)) {
        uint32_t token = age_fdt_be32(bytes + cursor);

        cursor += sizeof(uint32_t);
        if (token == AGE_FDT_BEGIN_NODE) {
            uint32_t name_start = cursor;

            while (cursor < structure_end && bytes[cursor] != 0U)
                ++cursor;
            if (cursor == structure_end)
                return -1;
            ++depth;
            if (depth == 2U &&
                age_fdt_string_equal(bytes + name_start,
                                       cursor - name_start + 1U, "cpus")) {
                cpus_depth = depth;
                address_cells = 1;
            } else if (cpus_depth && depth == cpus_depth + 1U) {
                cpu_depth = depth;
                cpu_named = age_fdt_name_prefix(
                    bytes + name_start, cursor - name_start + 1U, "cpu@");
                cpu_typed = 0;
                have_reg = 0;
                status_value = NULL;
                status_length = 0;
                cpu_capacity = UINT32_MAX;
            }
            cursor = (cursor + 4U) & ~3U;
        } else if (token == AGE_FDT_END_NODE) {
            if (!depth)
                return -1;
            if (cpu_depth == depth) {
                int status_available = !status_value ||
                    age_fdt_property_string(status_value, status_length,
                                              "okay") ||
                    age_fdt_property_string(status_value, status_length,
                                              "ok");

                if ((cpu_named || cpu_typed) && have_reg &&
                    status_available &&
                    age_fdt_mpidr_affinity(cpu_mpidr) !=
                        age_fdt_mpidr_affinity(boot_mpidr) &&
                    (!best_found || cpu_capacity < best_capacity)) {
                    best_status = status_value;
                    best_status_length = status_length;
                    best_node_end = cursor - sizeof(uint32_t);
                    best_mpidr = cpu_mpidr;
                    best_capacity = cpu_capacity;
                    best_found = 1;
                }
                cpu_depth = 0;
            }
            if (cpus_depth == depth)
                cpus_depth = 0;
            --depth;
        } else if (token == AGE_FDT_PROP) {
            uint32_t length;
            uint32_t name_offset;
            uint8_t *value;
            const uint8_t *name;
            size_t name_available;

            if (cursor > structure_end - 2U * sizeof(uint32_t))
                return -1;
            length = age_fdt_be32(bytes + cursor);
            name_offset = age_fdt_be32(bytes + cursor + 4U);
            cursor += 2U * sizeof(uint32_t);
            if (length > structure_end - cursor ||
                name_offset >= view.strings_size)
                return -1;
            value = bytes + cursor;
            name = strings + name_offset;
            name_available = view.strings_size - name_offset;
            if (age_fdt_string_equal(name, name_available, "status")) {
                status_name_offset = name_offset;
                have_status_name = 1;
            }
            if (cpus_depth && depth == cpus_depth &&
                age_fdt_string_equal(name, name_available,
                                       "#address-cells") &&
                length == 4U) {
                address_cells = age_fdt_be32(value);
            } else if (cpu_depth && depth == cpu_depth) {
                if (age_fdt_string_equal(name, name_available,
                                           "device_type") &&
                    age_fdt_property_string(value, length, "cpu")) {
                    cpu_typed = 1;
                } else if (age_fdt_string_equal(name, name_available,
                                                  "reg") &&
                           ((address_cells == 1U && length >= 4U) ||
                            (address_cells == 2U && length >= 8U))) {
                    cpu_mpidr = address_cells == 1U
                        ? age_fdt_be32(value)
                        : age_fdt_be64(value);
                    have_reg = 1;
                } else if (age_fdt_string_equal(name, name_available,
                                                  "status")) {
                    status_value = value;
                    status_length = length;
                } else if (age_fdt_string_equal(name, name_available,
                                                  "capacity-dmips-mhz") &&
                           length == 4U) {
                    cpu_capacity = age_fdt_be32(value);
                }
            }
            cursor = (cursor + length + 3U) & ~3U;
        } else if (token == AGE_FDT_NOP) {
            continue;
        } else if (token == AGE_FDT_END) {
            break;
        } else {
            return -1;
        }
    }
    if (!best_found)
        return -1;
    if (best_status) {
        if (best_status_length < 5U)
            return -1;
        best_status[0] = 'f';
        best_status[1] = 'a';
        best_status[2] = 'i';
        best_status[3] = 'l';
        best_status[4] = 0;
        for (cursor = 5U; cursor < best_status_length; ++cursor)
            best_status[cursor] = 0;
    } else {
        const uint32_t property_size = 5U * sizeof(uint32_t);
        const uint32_t status_string_size = 7U;

        if (!have_status_name) {
            uint32_t strings_end;
            uint32_t required_total;

            if (view.strings_offset > UINT32_MAX - view.strings_size)
                return -1;
            strings_end = view.strings_offset + view.strings_size;
            if (strings_end > UINT32_MAX - status_string_size)
                return -1;
            required_total = strings_end + status_string_size;
            if (required_total > limit)
                return -1;
            status_name_offset = view.strings_size;
            bytes[strings_end] = 's';
            bytes[strings_end + 1U] = 't';
            bytes[strings_end + 2U] = 'a';
            bytes[strings_end + 3U] = 't';
            bytes[strings_end + 4U] = 'u';
            bytes[strings_end + 5U] = 's';
            bytes[strings_end + 6U] = 0;
            view.strings_size += status_string_size;
            age_fdt_store_be32(bytes + 32U, view.strings_size);
            if (required_total > view.total_size) {
                view.total_size = required_total;
                age_fdt_store_be32(bytes + 4U, view.total_size);
            }
        }
        if (!best_node_end ||
            view.total_size > limit - property_size ||
            view.strings_offset > UINT32_MAX - property_size ||
            view.structure_size > UINT32_MAX - property_size)
            return -1;
        age_fdt_move(bytes + best_node_end + property_size,
                       bytes + best_node_end,
                       view.total_size - best_node_end);
        age_fdt_store_be32(bytes + best_node_end, AGE_FDT_PROP);
        age_fdt_store_be32(bytes + best_node_end + 4U, 5U);
        age_fdt_store_be32(bytes + best_node_end + 8U,
                             status_name_offset);
        bytes[best_node_end + 12U] = 'f';
        bytes[best_node_end + 13U] = 'a';
        bytes[best_node_end + 14U] = 'i';
        bytes[best_node_end + 15U] = 'l';
        bytes[best_node_end + 16U] = 0;
        bytes[best_node_end + 17U] = 0;
        bytes[best_node_end + 18U] = 0;
        bytes[best_node_end + 19U] = 0;
        age_fdt_store_be32(bytes + 4U,
                             view.total_size + property_size);
        age_fdt_store_be32(bytes + 12U,
                             view.strings_offset + property_size);
        age_fdt_store_be32(bytes + 36U,
                             view.structure_size + property_size);
    }
    *target_mpidr = best_mpidr;
    return 0;
}

static inline int age_fdt_psci_conduit(const void *blob,
                                         size_t limit,
                                         uint32_t *conduit)
{
    struct age_fdt_view view;
    const uint8_t *bytes;
    const uint8_t *strings;
    uint32_t structure_end;
    uint32_t cursor;
    uint32_t depth = 0;
    uint32_t psci_depth = 0;

    if (!blob || !conduit || age_fdt_view_init(blob, limit, &view) != 0)
        return -1;
    bytes = view.bytes;
    strings = bytes + view.strings_offset;
    structure_end = view.structure_offset + view.structure_size;
    cursor = view.structure_offset;
    while (cursor <= structure_end - sizeof(uint32_t)) {
        uint32_t token = age_fdt_be32(bytes + cursor);

        cursor += sizeof(uint32_t);
        if (token == AGE_FDT_BEGIN_NODE) {
            uint32_t name_start = cursor;

            while (cursor < structure_end && bytes[cursor] != 0U)
                ++cursor;
            if (cursor == structure_end)
                return -1;
            ++depth;
            if (age_fdt_name_prefix(bytes + name_start,
                                      cursor - name_start + 1U, "psci"))
                psci_depth = depth;
            cursor = (cursor + 4U) & ~3U;
        } else if (token == AGE_FDT_END_NODE) {
            if (!depth)
                return -1;
            if (psci_depth == depth)
                psci_depth = 0;
            --depth;
        } else if (token == AGE_FDT_PROP) {
            uint32_t length;
            uint32_t name_offset;
            const uint8_t *name;
            size_t name_available;

            if (cursor > structure_end - 2U * sizeof(uint32_t))
                return -1;
            length = age_fdt_be32(bytes + cursor);
            name_offset = age_fdt_be32(bytes + cursor + 4U);
            cursor += 2U * sizeof(uint32_t);
            if (length > structure_end - cursor ||
                name_offset >= view.strings_size)
                return -1;
            name = strings + name_offset;
            name_available = view.strings_size - name_offset;
            if (psci_depth && depth == psci_depth &&
                age_fdt_string_equal(name, name_available, "method")) {
                if (age_fdt_property_string(bytes + cursor, length,
                                              "smc")) {
                    *conduit = 1U;
                    return 0;
                }
                if (age_fdt_property_string(bytes + cursor, length,
                                              "hvc")) {
                    *conduit = 2U;
                    return 0;
                }
                return -1;
            }
            cursor = (cursor + length + 3U) & ~3U;
        } else if (token == AGE_FDT_NOP) {
            continue;
        } else if (token == AGE_FDT_END) {
            break;
        } else {
            return -1;
        }
    }
    return -1;
}

#endif
