#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "age_fdt.h"

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (!(expression)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,       \
                    __LINE__, #expression);                                   \
            return 1;                                                         \
        }                                                                     \
    } while (0)

#define FIXTURE_CAPACITY 512U
#define RESERVE_OFFSET 40U
#define INITRD_START 0xa9000000ULL
#define INITRD_END 0xa9800000ULL
#define AGE_START 0x83000000ULL
#define AGE_SIZE 0x06000000ULL
#define MODULE_HEAP_START 0xe0000000ULL
#define MODULE_HEAP_SIZE 0x0c800000ULL

static const char fixture_strings[] =
    "linux,initrd-start\0"
    "linux,initrd-end\0";

static void append_be32(uint8_t *bytes, uint32_t *cursor, uint32_t value)
{
    age_fdt_store_be32(bytes + *cursor, value);
    *cursor += 4U;
}

static void append_bytes(uint8_t *bytes, uint32_t *cursor,
                         const void *source, uint32_t size)
{
    memcpy(bytes + *cursor, source, size);
    *cursor += size;
    while (*cursor % 4U)
        bytes[(*cursor)++] = 0U;
}

static uint32_t build_fixture(uint8_t *bytes, int reserve_slack,
                              uint64_t existing_address,
                              uint64_t existing_size, int include_initrd_end)
{
    static const char chosen[] = "chosen";
    uint32_t reserve_entries = existing_size ? 2U : 1U;
    uint32_t structure_offset =
        RESERVE_OFFSET + reserve_entries * AGE_FDT_RESERVE_ENTRY_SIZE;
    uint32_t structure_start;
    uint32_t strings_offset;
    uint32_t cursor;

    memset(bytes, 0, FIXTURE_CAPACITY);
    if (reserve_slack)
        structure_offset += AGE_FDT_RESERVE_ENTRY_SIZE;

    if (existing_size) {
        age_fdt_store_be64(bytes + RESERVE_OFFSET, existing_address);
        age_fdt_store_be64(bytes + RESERVE_OFFSET + 8U, existing_size);
    }

    structure_start = structure_offset;
    cursor = structure_start;
    append_be32(bytes, &cursor, AGE_FDT_BEGIN_NODE);
    append_bytes(bytes, &cursor, "", 1U);
    append_be32(bytes, &cursor, AGE_FDT_BEGIN_NODE);
    append_bytes(bytes, &cursor, chosen, sizeof(chosen));

    append_be32(bytes, &cursor, AGE_FDT_PROP);
    append_be32(bytes, &cursor, 8U);
    append_be32(bytes, &cursor, 0U);
    age_fdt_store_be64(bytes + cursor, INITRD_START);
    cursor += 8U;

    if (include_initrd_end) {
        append_be32(bytes, &cursor, AGE_FDT_PROP);
        append_be32(bytes, &cursor, 8U);
        append_be32(bytes, &cursor,
                    (uint32_t)sizeof("linux,initrd-start"));
        age_fdt_store_be64(bytes + cursor, INITRD_END);
        cursor += 8U;
    }

    append_be32(bytes, &cursor, AGE_FDT_END_NODE);
    append_be32(bytes, &cursor, AGE_FDT_END_NODE);
    append_be32(bytes, &cursor, AGE_FDT_END);
    strings_offset = cursor;
    memcpy(bytes + cursor, fixture_strings, sizeof(fixture_strings));
    cursor += sizeof(fixture_strings);

    age_fdt_store_be32(bytes, AGE_FDT_MAGIC);
    age_fdt_store_be32(bytes + 4U, cursor);
    age_fdt_store_be32(bytes + 8U, structure_offset);
    age_fdt_store_be32(bytes + 12U, strings_offset);
    age_fdt_store_be32(bytes + 16U, RESERVE_OFFSET);
    age_fdt_store_be32(bytes + 20U, 17U);
    age_fdt_store_be32(bytes + 24U, 16U);
    age_fdt_store_be32(bytes + 28U, 0U);
    age_fdt_store_be32(bytes + 32U, sizeof(fixture_strings));
    age_fdt_store_be32(bytes + 36U, strings_offset - structure_start);
    return cursor;
}

static int check_initrd(const uint8_t *bytes, size_t limit)
{
    uint64_t start = 0;
    uint64_t end = 0;
    int present = 0;

    CHECK(age_fdt_find_initrd(bytes, limit, &start, &end, &present) == 0);
    CHECK(present == 1);
    CHECK(start == INITRD_START);
    CHECK(end == INITRD_END);
    return 0;
}

static int test_insert_with_shift(void)
{
    uint8_t source[FIXTURE_CAPACITY];
    uint8_t destination[FIXTURE_CAPACITY];
    uint32_t original_size = build_fixture(source, 0, 0, 0, 1);
    uint32_t original_structure = age_fdt_be32(source + 8U);
    uint32_t original_strings = age_fdt_be32(source + 12U);
    size_t output_size = 0;

    CHECK(age_fdt_copy_add_memreserve(destination, sizeof(destination),
                                        source, AGE_START, AGE_SIZE,
                                        &output_size) == 0);
    CHECK(output_size == original_size + AGE_FDT_RESERVE_ENTRY_SIZE);
    CHECK(age_fdt_be32(destination + 8U) ==
          original_structure + AGE_FDT_RESERVE_ENTRY_SIZE);
    CHECK(age_fdt_be32(destination + 12U) ==
          original_strings + AGE_FDT_RESERVE_ENTRY_SIZE);
    CHECK(age_fdt_be64(destination + RESERVE_OFFSET) == AGE_START);
    CHECK(age_fdt_be64(destination + RESERVE_OFFSET + 8U) == AGE_SIZE);
    CHECK(age_fdt_be64(destination + RESERVE_OFFSET + 16U) == 0U);
    CHECK(check_initrd(destination, output_size) == 0);
    return 0;
}

static int test_insert_into_slack(void)
{
    uint8_t source[FIXTURE_CAPACITY];
    uint8_t destination[FIXTURE_CAPACITY];
    uint32_t original_size = build_fixture(source, 1, 0, 0, 1);
    uint32_t original_structure = age_fdt_be32(source + 8U);
    size_t output_size = 0;

    CHECK(age_fdt_copy_add_memreserve(destination, sizeof(destination),
                                        source, AGE_START, AGE_SIZE,
                                        &output_size) == 0);
    CHECK(output_size == original_size);
    CHECK(age_fdt_be32(destination + 8U) == original_structure);
    CHECK(check_initrd(destination, output_size) == 0);
    return 0;
}

static int test_insert_two_ranges_in_place(void)
{
    uint8_t source[FIXTURE_CAPACITY];
    uint8_t destination[FIXTURE_CAPACITY];
    uint32_t original_size = build_fixture(source, 0, 0, 0, 1);
    size_t output_size = 0;

    CHECK(age_fdt_copy_add_memreserve(destination, sizeof(destination),
                                        source, AGE_START, AGE_SIZE,
                                        &output_size) == 0);
    CHECK(age_fdt_copy_add_memreserve(
              destination, sizeof(destination), destination,
              MODULE_HEAP_START, MODULE_HEAP_SIZE, &output_size) == 0);
    CHECK(output_size == original_size +
                             2U * AGE_FDT_RESERVE_ENTRY_SIZE);
    CHECK(age_fdt_be64(destination + RESERVE_OFFSET) == AGE_START);
    CHECK(age_fdt_be64(destination + RESERVE_OFFSET + 16U) ==
          MODULE_HEAP_START);
    CHECK(age_fdt_be64(destination + RESERVE_OFFSET + 24U) ==
          MODULE_HEAP_SIZE);
    CHECK(check_initrd(destination, output_size) == 0);
    return 0;
}

static int test_existing_reservations(void)
{
    uint8_t source[FIXTURE_CAPACITY];
    uint8_t destination[FIXTURE_CAPACITY];
    uint32_t original_size;
    size_t output_size = 0;

    original_size = build_fixture(source, 0, AGE_START, AGE_SIZE, 1);
    CHECK(age_fdt_copy_add_memreserve(destination, sizeof(destination),
                                        source, AGE_START, AGE_SIZE,
                                        &output_size) == 0);
    CHECK(output_size == original_size);

    build_fixture(source, 0, AGE_START + 0x1000U, 0x1000U, 1);
    CHECK(age_fdt_copy_add_memreserve(destination, sizeof(destination),
                                        source, AGE_START, AGE_SIZE,
                                        &output_size) != 0);

    build_fixture(source, 0, AGE_START - 0x1000U,
                  AGE_SIZE + 0x2000U, 1);
    CHECK(age_fdt_copy_add_memreserve(destination, sizeof(destination),
                                        source, AGE_START, AGE_SIZE,
                                        &output_size) != 0);
    return 0;
}

static int test_rejects_malformed_and_small_destination(void)
{
    uint8_t source[FIXTURE_CAPACITY];
    uint8_t destination[FIXTURE_CAPACITY];
    uint64_t start = 0;
    uint64_t end = 0;
    size_t output_size = 0;
    int present = 0;

    build_fixture(source, 0, 0, 0, 0);
    CHECK(age_fdt_find_initrd(source, sizeof(source), &start, &end,
                                &present) != 0);

    build_fixture(source, 0, 0, 0, 1);
    CHECK(age_fdt_copy_add_memreserve(destination,
                                        age_fdt_be32(source + 4U), source,
                                        AGE_START, AGE_SIZE,
                                        &output_size) != 0);
    age_fdt_store_be32(source + 12U, UINT32_MAX);
    CHECK(age_fdt_find_initrd(source, sizeof(source), &start, &end,
                                &present) != 0);
    return 0;
}

int main(void)
{
    uint8_t fixture[FIXTURE_CAPACITY];
    uint32_t fixture_size = build_fixture(fixture, 0, 0, 0, 1);

    CHECK(check_initrd(fixture, fixture_size) == 0);
    CHECK(test_insert_with_shift() == 0);
    CHECK(test_insert_into_slack() == 0);
    CHECK(test_insert_two_ranges_in_place() == 0);
    CHECK(test_existing_reservations() == 0);
    CHECK(test_rejects_malformed_and_small_destination() == 0);
    puts("age fdt harness: OK");
    return 0;
}
