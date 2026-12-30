#include <stddef.h>
#include <stdint.h>

#include "include/age_boot_common.h"
#include "include/age_config.h"
#include "include/age_fdt.h"
#include "include/age_firmware.h"
#include "age/boot_trace.h"

#define OUTER_SIZE AGE_FIRMWARE_OUTER_SIZE
#define INNER_OFFSET AGE_FIRMWARE_INNER_OFFSET

_Static_assert(AGE_DTB_CAPACITY <= 2ULL * 1024ULL * 1024ULL,
               "ARM64 boot DTB must fit within 2 MiB");
_Static_assert((AGE_DTB_ADDR & ((2ULL * 1024ULL * 1024ULL) - 1ULL)) == 0U,
               "relocated DTB must be 2 MiB aligned");
_Static_assert(AGE_STAGE_SIZE > AGE_DTB_CAPACITY,
               "Arrogance carveout must leave room for the resident image");
_Static_assert(AGE_LOAD_ADDR >= KERNEL_BASE_ADDR &&
                   AGE_LOAD_ADDR + AGE_STAGE_SIZE <=
                       KERNEL_BASE_ADDR + KERNEL_REGION_SIZE,
               "Arrogance carveout must stay inside the ABL Kernel region");
_Static_assert((AGE_MODULE_HEAP_ADDR & ((2ULL * 1024ULL * 1024ULL) - 1ULL)) ==
                   0U &&
                   (AGE_MODULE_HEAP_SIZE &
                    ((2ULL * 1024ULL * 1024ULL) - 1ULL)) == 0U,
               "Arrogance module heap must use complete 2 MiB ranges");
_Static_assert(AGE_MODULE_HEAP_ADDR >= KERNEL_BASE_ADDR + KERNEL_REGION_SIZE,
               "Arrogance module heap must start after the ABL Kernel region");
/* The resident MMU builds one L2 table per 1 GiB L1 slot: the stage and the
 * module heap may not share a slot, or age_mmu_enable() refuses to start. */
_Static_assert((AGE_MODULE_HEAP_ADDR >> 30) != (AGE_LOAD_ADDR >> 30),
               "Arrogance module heap must not share a 1 GiB L1 slot with the carveout");
_Static_assert(AGE_MODULE_HEAP_ADDR >= AGE_MODULE_HEAP_MIN_ADDR,
               "Arrogance module heap starts before the platform limit");
_Static_assert(AGE_MODULE_HEAP_END <= AGE_MODULE_HEAP_MAX_ADDR,
               "Arrogance module heap ends after the platform limit");
/* The inner shell is linked where the bootloader drops it, so the offset the
 * Makefile links with has to match the manifest geometry exactly. */
_Static_assert(INNER_OFFSET == AGE_INNER_OFFSET,
               "inner shell link offset disagrees with the manifest geometry");
_Static_assert(AGE_BOOT_STACK_SIZE >= 16ULL * 1024ULL &&
                   (AGE_BOOT_STACK_SIZE & 15U) == 0U &&
                   AGE_BOOT_STACK_ADDR >= AGE_MODULE_HEAP_ADDR,
               "Arrogance bootstrap stack must fit inside the module heap");
_Static_assert(AGE_BOOT_TRACE_SIZE == AGE_BOOT_TRACE_REGION_SIZE,
               "Arrogance boot trace size mismatch");

extern uint64_t dtb_addr;
extern uint8_t firmware_start[] __asm__("_start");
const uint64_t age_boot_stack_top_value = AGE_BOOT_STACK_TOP;

static void outer_halt(void) __attribute__((noreturn));
static void outer_fail(uint32_t error, uint64_t detail0, uint64_t detail1)
    __attribute__((noreturn));

static void outer_halt(void)
{
    for (;;) {
        __asm__ volatile("wfe");
    }
}

static uint64_t outer_counter(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value));
    return value;
}

static void outer_trace(uint32_t stage, int32_t status,
                        uint64_t detail0, uint64_t detail1)
{
    struct age_boot_trace *trace =
        (struct age_boot_trace *)AGE_BOOT_TRACE_ADDR;

    age_boot_trace_append(trace, stage, status, outer_counter(),
                            detail0, detail1);
    (void)age_clean_data_range(AGE_BOOT_TRACE_ADDR,
                                 AGE_BOOT_TRACE_REGION_SIZE);
}

static void outer_fail(uint32_t error, uint64_t detail0, uint64_t detail1)
{
    outer_trace(AGE_BOOT_STAGE_FAILURE, -(int32_t)error, detail0, detail1);
#if AGE_FAILOVER_TO_LINUX
    {
        uint64_t base = (uint64_t)firmware_start;
        const uint8_t *manifest = (const uint8_t *)(base + OUTER_SIZE);
        uint32_t hook_word = age_load_le32(
            manifest + AGE_FIRMWARE_KERNEL_HOOK_WORD_OFFSET);
        uint32_t hook_offset = age_load_le32(
            manifest + AGE_FIRMWARE_KERNEL_HOOK_OFFSET_OFFSET);

        if (age_load_le64(manifest + AGE_FIRMWARE_MAGIC_OFFSET) ==
                AGE_FIRMWARE_MAGIC &&
            (hook_offset == 0U || hook_offset == 4U) &&
            (hook_word >> 26) == 0x05U && dtb_addr != 0U) {
            *(volatile uint32_t *)(uintptr_t)(KERNEL_BASE_ADDR + hook_offset) =
                hook_word;
            (void)age_sync_instruction_range(KERNEL_BASE_ADDR,
                                             AGE_ARM64_IMAGE_HEADER_SIZE);
            __asm__ volatile(
                "msr daifset, #0xf\n"
                "dsb sy\n"
                "isb\n"
                "mov x0, %[dtb]\n"
                "mov x1, #0\n"
                "mov x2, #0\n"
                "mov x3, #0\n"
                "br  %[entry]\n"
                :: [dtb] "r" (dtb_addr),
                   [entry] "r" ((uint64_t)KERNEL_BASE_ADDR)
                : "x0", "x1", "x2", "x3", "memory"
            );
        }
    }
#endif
    outer_halt();
}

void outer_main(void)
{
    uint64_t base = (uint64_t)firmware_start;
    const uint8_t *firmware_header = (const uint8_t *)(base + OUTER_SIZE);
    uint64_t firmware_size;
    uint64_t inner_size;
    uint64_t inner_entry_offset;
    uint64_t inner_source = base + INNER_OFFSET;
    uint64_t inner_destination = AGE_LOAD_ADDR + INNER_OFFSET;
    uint64_t relocated_dtb = AGE_DTB_ADDR;
    uint64_t initrd_start;
    uint64_t initrd_end;
    uint64_t initrd_size;
    size_t relocated_dtb_size;
    int initrd_present;

    age_boot_trace_begin((struct age_boot_trace *)AGE_BOOT_TRACE_ADDR);
    outer_trace(AGE_BOOT_STAGE_OUTER_ENTRY, AGE_BOOT_ERROR_NONE,
                dtb_addr, base);
    firmware_size = age_load_le64((const uint8_t *)base + 16U);
    if (firmware_size < INNER_OFFSET || firmware_size > KERNEL_REGION_SIZE)
        outer_fail(AGE_BOOT_ERROR_FIRMWARE_BOUNDS,
                   firmware_size, KERNEL_REGION_SIZE);
    if (age_load_le64(firmware_header + AGE_FIRMWARE_MAGIC_OFFSET) !=
            AGE_FIRMWARE_MAGIC ||
        age_load_le32(firmware_header + AGE_FIRMWARE_VERSION_OFFSET) !=
            AGE_FIRMWARE_VERSION ||
        age_load_le32(firmware_header + AGE_FIRMWARE_HEADER_SIZE_OFFSET) !=
            AGE_FIRMWARE_HEADER_SIZE ||
        age_load_le32(firmware_header + AGE_FIRMWARE_PREFIX_CRC32C_OFFSET) !=
            age_crc32c(firmware_header, AGE_FIRMWARE_PREFIX_SIZE))
        outer_fail(AGE_BOOT_ERROR_FIRMWARE_MANIFEST,
                   firmware_size, OUTER_SIZE);
    inner_size = age_load_le64(
        firmware_header + AGE_FIRMWARE_INNER_SIZE_OFFSET);
    if (inner_size == 0 || inner_size > AGE_INNER_MAX_SIZE ||
        age_load_le64(firmware_header +
                        AGE_FIRMWARE_INNER_SIZE_INVERSE_OFFSET) !=
            (inner_size ^ UINT64_MAX) ||
        age_load_le64(firmware_header + AGE_FIRMWARE_TOTAL_SIZE_OFFSET) !=
            firmware_size ||
        firmware_size != INNER_OFFSET + inner_size)
        outer_fail(AGE_BOOT_ERROR_FIRMWARE_BOUNDS,
                   firmware_size, inner_size);
    if (age_load_le32(firmware_header +
                        AGE_FIRMWARE_INNER_CRC32C_OFFSET) !=
        age_crc32c((const void *)inner_source, (size_t)inner_size))
        outer_fail(AGE_BOOT_ERROR_FIRMWARE_CRC,
                   inner_source, inner_size);
    if (age_arm64_image_entry_offset((const uint8_t *)inner_source,
                                       (size_t)inner_size,
                                       &inner_entry_offset) != 0 ||
        inner_entry_offset != 0U)
        outer_fail(AGE_BOOT_ERROR_INNER_IMAGE,
                   inner_source, inner_size);
    outer_trace(AGE_BOOT_STAGE_FIRMWARE_VALIDATED, AGE_BOOT_ERROR_NONE,
                firmware_size, inner_size);
    if (!age_valid_dtb_address(dtb_addr))
        outer_fail(AGE_BOOT_ERROR_DTB_INVALID, dtb_addr, 0U);
    if (inner_source != inner_destination)
        outer_fail(AGE_BOOT_ERROR_MEMORY_LAYOUT,
                   inner_source, inner_destination);
    if (age_ranges_overlap(inner_source, inner_size,
                             AGE_MODULE_HEAP_ADDR,
                             AGE_MODULE_HEAP_SIZE))
        outer_fail(AGE_BOOT_ERROR_MEMORY_LAYOUT,
                   inner_source, inner_size);
    if (age_ranges_overlap(dtb_addr, AGE_ARM64_IMAGE_HEADER_SIZE,
                             AGE_LOAD_ADDR, AGE_STAGE_SIZE))
        outer_fail(AGE_BOOT_ERROR_DTB_INVALID, dtb_addr, AGE_LOAD_ADDR);
    if (age_fdt_find_initrd((const void *)dtb_addr,
                              (size_t)AGE_DTB_CAPACITY,
                              &initrd_start, &initrd_end,
                              &initrd_present) != 0)
        outer_fail(AGE_BOOT_ERROR_DTB_INVALID, dtb_addr,
                   AGE_DTB_CAPACITY);
    if (initrd_present) {
        initrd_size = initrd_end - initrd_start;
        if (age_ranges_overlap(initrd_start, initrd_size,
                             AGE_LOAD_ADDR, AGE_STAGE_SIZE) ||
            age_ranges_overlap(initrd_start, initrd_size,
                                 AGE_MODULE_HEAP_ADDR,
                                 AGE_MODULE_HEAP_SIZE))
            outer_fail(AGE_BOOT_ERROR_INITRD_COLLISION,
                       initrd_start, initrd_size);
    }
    /*
     * Linux has to be told to stay out of AGE's windows, and the reservations
     * must be visible to the kernel wherever the bootloader put the original
     * blob, so AGE publishes its own copy and hands that one over.
     */
    if (age_fdt_copy_add_memreserve(
            (void *)relocated_dtb, (size_t)AGE_DTB_CAPACITY,
            (const void *)dtb_addr, AGE_LOAD_ADDR, AGE_STAGE_SIZE,
            &relocated_dtb_size) != 0)
        outer_fail(AGE_BOOT_ERROR_DTB_RELOCATION,
                   dtb_addr, AGE_LOAD_ADDR);
    if (age_fdt_copy_add_memreserve(
            (void *)relocated_dtb, (size_t)AGE_DTB_CAPACITY,
            (const void *)relocated_dtb, AGE_MODULE_HEAP_ADDR,
            AGE_MODULE_HEAP_SIZE, &relocated_dtb_size) != 0)
        outer_fail(AGE_BOOT_ERROR_DTB_RELOCATION,
                   AGE_MODULE_HEAP_ADDR, AGE_MODULE_HEAP_SIZE);
    if (age_sync_instruction_range(relocated_dtb,
                                     relocated_dtb_size) != 0)
        outer_fail(AGE_BOOT_ERROR_CACHE_MAINTENANCE,
                   relocated_dtb, relocated_dtb_size);
    outer_trace(AGE_BOOT_STAGE_DTB_RELOCATED, AGE_BOOT_ERROR_NONE,
                relocated_dtb, relocated_dtb_size);

    age_sync_instruction_range(inner_destination, (size_t)inner_size);
    outer_trace(AGE_BOOT_STAGE_INNER_RELOCATED, AGE_BOOT_ERROR_NONE,
                inner_destination, inner_size);
    __asm__ volatile(
        "dsb sy\n"
        "isb\n"
        "mov x0, %[dtb]\n"
        "br  %[entry]\n"
        :: [dtb] "r" (relocated_dtb), [entry] "r" (inner_destination)
        : "x0", "memory"
    );

    __builtin_unreachable();
}
