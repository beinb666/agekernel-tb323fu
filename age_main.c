#include <stddef.h>
#include <stdint.h>

#include "include/age_boot_common.h"
#include "include/age_config.h"
#include "include/age_fdt.h"
#include "include/age_firmware.h"
#include "age/boot_trace.h"
#include "age/agent_abi.h"
#include "age/ipc.h"
#include "age/psci.h"

extern uint64_t dtb_addr_from_abl;
extern uint8_t bss_start[] __asm__("_bss_start");
extern uint8_t bss_end[] __asm__("_bss_end");
extern void age_resident_secondary_entry(void);

_Static_assert(AGE_XOX_POOL_ADDR >= AGE_LOAD_ADDR,
               "Arrogance XOX pool must remain inside the carveout");
_Static_assert(AGE_XOX_POOL_ADDR + AGE_XOX_POOL_SIZE ==
                   AGE_PERSIST_ADDR,
               "Arrogance XOX pool must end at persistence");
_Static_assert(AGE_PERSIST_ADDR + AGE_PERSIST_SIZE == AGE_IPC_ADDR,
               "Arrogance persistence and IPC windows must be contiguous");
_Static_assert(AGE_IPC_ADDR + AGE_IPC_SIZE == AGE_DTB_ADDR,
               "Arrogance IPC and DTB windows must be contiguous");
_Static_assert(AGE_AGENT_MAILBOX_ADDR >=
                   AGE_IPC_ADDR + sizeof(struct age_ipc_region) &&
                   AGE_AGENT_MAILBOX_ADDR + AGE_AGENT_MAILBOX_SIZE <=
                   AGE_BOOT_TRACE_ADDR,
               "Arrogance agent mailbox overlaps the IPC or boot trace region");
_Static_assert(AGE_MODULE_HEAP_ADDR >= AGE_LOAD_ADDR + AGE_STAGE_SIZE,
               "Arrogance module heap must not overlap the resident stage");
_Static_assert(AGE_MODULE_MEMORY_LIMIT <= AGE_MODULE_HEAP_SIZE,
               "Arrogance module quota must fit the module heap");
_Static_assert(AGE_MODULE_MEMORY_LIMIT <= AGE_MODULE_ARENA_SIZE,
               "Arrogance module quota must exclude the bootstrap stack");
_Static_assert(AGE_BOOT_TRACE_SIZE == AGE_BOOT_TRACE_REGION_SIZE,
               "Arrogance boot trace size mismatch");

static void age_halt(void) __attribute__((noreturn));
static void age_fail(uint32_t error, uint64_t detail0, uint64_t detail1)
    __attribute__((noreturn));

static void age_halt(void)
{
    for (;;) {
        __asm__ volatile("wfe");
    }
}

/*
 * Linux handoff state.  Once the embedded kernel is in place and its entry is
 * known, every later failure can still boot Linux instead of parking the CPU in
 * age_halt(), which is otherwise unobservable without a debug UART.  The switch
 * is compile-time so a release image keeps the strict halt behaviour.
 */
struct age_linux_boot {
    uint64_t entry;
    uint64_t dtb;
    int armed;
};

static struct age_linux_boot age_linux_boot;

static void age_enter_linux(uint64_t entry, uint64_t dtb)
    __attribute__((noreturn, unused));

static void age_enter_linux(uint64_t entry, uint64_t dtb)
{
    __asm__ volatile(
        "msr daifset, #0xf\n"
        "dsb sy\n"
        "isb\n"
        "mov x0, %[dtb]\n"
        "mov x1, #0\n"
        "mov x2, #0\n"
        "mov x3, #0\n"
        "br  %[entry]\n"
        ::
        [dtb] "r" (dtb),
        [entry] "r" (entry)
        : "x0", "x1", "x2", "x3", "memory"
    );
    __builtin_unreachable();
}

static void age_zero_bss(void)
{
    uint8_t *cursor = bss_start;

    while (cursor < bss_end)
        *cursor++ = 0;
}

static uint64_t age_read_mpidr(void)
{
    uint64_t mpidr;

    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    return mpidr;
}

static uint64_t age_counter(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value));
    return value;
}

static void age_trace(uint32_t stage, int32_t status,
                        uint64_t detail0, uint64_t detail1)
{
    struct age_boot_trace *trace =
        (struct age_boot_trace *)AGE_BOOT_TRACE_ADDR;

    if (!age_boot_trace_valid(trace))
        age_boot_trace_begin(trace);
    age_boot_trace_append(trace, stage, status, age_counter(),
                            detail0, detail1);
    (void)age_clean_data_range(AGE_BOOT_TRACE_ADDR,
                                 AGE_BOOT_TRACE_REGION_SIZE);
}

static void age_fail(uint32_t error, uint64_t detail0, uint64_t detail1)
{
    age_trace(AGE_BOOT_STAGE_FAILURE, -(int32_t)error, detail0, detail1);
#if AGE_FAILOVER_TO_LINUX
    /*
     * With a debug UART unavailable, a halt leaves no way to read the trace
     * that was just written.  Booting the embedded kernel instead lets the
     * Linux side pick the record up and report which stage failed.
     */
    if (age_linux_boot.armed)
        age_enter_linux(age_linux_boot.entry, age_linux_boot.dtb);
#endif
    age_halt();
}

static uint64_t age_counter_frequency(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(value));
    return value;
}

static void age_prepare_ipc(uint64_t resident_mpidr)
{
    volatile struct age_ipc_region *ipc =
        (volatile struct age_ipc_region *)AGE_IPC_ADDR;
    uint64_t generation = 1;
    size_t index;

    if (ipc->magic == AGE_IPC_MAGIC &&
        ipc->version == AGE_IPC_VERSION &&
        ipc->struct_size == sizeof(*ipc) &&
        ipc->boot_generation != UINT64_MAX)
        generation = ipc->boot_generation + 1U;
    for (index = 0; index < sizeof(*ipc); ++index)
        ((volatile uint8_t *)ipc)[index] = 0;
    ipc->magic = AGE_IPC_MAGIC;
    ipc->version = AGE_IPC_VERSION;
    ipc->struct_size = sizeof(*ipc);
    ipc->runtime_state = AGE_IPC_RUNTIME_BOOTING;
    ipc->boot_generation = generation;
    ipc->resident_mpidr = resident_mpidr;
    age_ipc_state_store(&ipc->control, AGE_IPC_IDLE);
    age_ipc_state_store(&ipc->service, AGE_IPC_IDLE);
    ipc->control_ring.slot_count = AGE_IPC_RING_SLOTS;
}

static void age_prepare_agent_mailbox(void)
{
    volatile struct age_agent_mailbox *mailbox =
        (volatile struct age_agent_mailbox *)AGE_AGENT_MAILBOX_ADDR;

    for (size_t index = 0; index < sizeof(*mailbox); ++index)
        ((volatile uint8_t *)mailbox)[index] = 0;
    mailbox->magic = AGE_AGENT_MAGIC;
    mailbox->version_major = age_version_major(AGE_AGENT_ABI_VERSION);
    mailbox->version_minor = age_version_minor(AGE_AGENT_ABI_VERSION);
    mailbox->struct_size = sizeof(*mailbox);
    age_agent_state_store(mailbox, AGE_AGENT_IDLE);
    (void)age_clean_data_range(AGE_AGENT_MAILBOX_ADDR,
                                 sizeof(*mailbox));
}

static void age_start_resident(uint64_t dtb)
{
    volatile struct age_ipc_region *ipc =
        (volatile struct age_ipc_region *)AGE_IPC_ADDR;
    uint64_t resident_mpidr;
    uint64_t start_counter;
    uint64_t timeout_ticks;
    uint64_t frequency;
    uint32_t conduit;
    int64_t psci_status;

    if (age_fdt_psci_conduit((const void *)dtb,
                               AGE_DTB_CAPACITY, &conduit) != 0)
        age_fail(AGE_BOOT_ERROR_PSCI_DISCOVERY, dtb, 0U);
    if (age_fdt_select_resident_cpu((void *)dtb, AGE_DTB_CAPACITY,
                                      age_read_mpidr(),
                                      &resident_mpidr) != 0)
        age_fail(AGE_BOOT_ERROR_RESIDENT_CPU, dtb, age_read_mpidr());
    age_trace(AGE_BOOT_STAGE_RESIDENT_STARTING, AGE_BOOT_ERROR_NONE,
                resident_mpidr, conduit);
    age_prepare_ipc(resident_mpidr);
    age_prepare_agent_mailbox();
    if (age_sync_instruction_range(dtb, AGE_DTB_CAPACITY) != 0 ||
        age_sync_instruction_range(AGE_IPC_ADDR, sizeof(*ipc)) != 0)
        age_fail(AGE_BOOT_ERROR_CACHE_MAINTENANCE,
                   AGE_IPC_ADDR, sizeof(*ipc));
    psci_status = age_psci_call(
        conduit, AGE_PSCI_CPU_ON_64, resident_mpidr,
        (uint64_t)(uintptr_t)age_resident_secondary_entry, conduit);
    if (psci_status != 0)
        age_fail(AGE_BOOT_ERROR_RESIDENT_START,
                   resident_mpidr, (uint64_t)psci_status);
    frequency = age_counter_frequency();
    if (!frequency || frequency > UINT64_MAX / 5U)
        age_fail(AGE_BOOT_ERROR_RESIDENT_TIMEOUT, frequency, 0U);
    timeout_ticks = frequency * 5U;
    start_counter = age_counter();
    for (;;) {
        if (age_invalidate_data_range(
                (uint64_t)(uintptr_t)&ipc->runtime_state,
                sizeof(ipc->runtime_state)) != 0)
            age_fail(AGE_BOOT_ERROR_CACHE_MAINTENANCE,
                       (uint64_t)(uintptr_t)&ipc->runtime_state,
                       sizeof(ipc->runtime_state));
        if (ipc->runtime_state == AGE_IPC_RUNTIME_READY) {
            age_trace(AGE_BOOT_STAGE_RESIDENT_READY,
                        AGE_BOOT_ERROR_NONE, resident_mpidr,
                        ipc->boot_generation);
            return;
        }
        if (ipc->runtime_state == AGE_IPC_RUNTIME_PANIC)
            age_fail(AGE_BOOT_ERROR_RESIDENT_PANIC,
                       resident_mpidr, ipc->boot_generation);
        if (age_counter() - start_counter >= timeout_ticks)
            age_fail(AGE_BOOT_ERROR_RESIDENT_TIMEOUT,
                       resident_mpidr, timeout_ticks);
        __asm__ volatile("yield");
    }
}

/*
 * One control-ring round trip driven from the boot CPU.  The resident polls the
 * ring from its own loop, so this needs no Linux at all: the two cores just
 * agree on the shared slot with clean/invalidate of the cache lines.
 */
static int age_ring_call(uint32_t index, uint32_t opcode,
                         const void *request, uint32_t request_size,
                         void *response, uint32_t response_capacity,
                         uint32_t *response_size)
{
    volatile struct age_ipc_region *ipc =
        (volatile struct age_ipc_region *)AGE_IPC_ADDR;
    volatile struct age_ipc_ring_slot *slot =
        &ipc->control_ring.slots[index];
    uint64_t frequency = age_counter_frequency();
    uint64_t deadline;
    uint64_t state;
    age_status_t status;
    uint32_t actual;
    uint32_t i;

    if (!frequency || request_size > AGE_IPC_RING_SLOT_DATA_SIZE ||
        response_capacity > AGE_IPC_RING_SLOT_DATA_SIZE)
        return -1;
    for (i = 0U; i < request_size; ++i)
        slot->payload[i] = ((const uint8_t *)request)[i];
    slot->opcode = opcode;
    slot->sequence = index + 1U;
    slot->status = AGE_EPENDING;
    slot->request_size = request_size;
    slot->response_size = 0U;
    (void)age_clean_data_range((uint64_t)(uintptr_t)slot, sizeof(*slot));
    slot->state = AGE_IPC_RING_REQUEST;
    (void)age_clean_data_range((uint64_t)(uintptr_t)&slot->state,
                                 sizeof(slot->state));
    deadline = age_counter() + frequency * 2U;
    for (;;) {
        (void)age_invalidate_data_range((uint64_t)(uintptr_t)&slot->state,
                                          sizeof(slot->state));
        state = slot->state;
        if (state == AGE_IPC_RING_RESPONSE)
            break;
        if (age_counter() >= deadline)
            return -2;
        __asm__ volatile("yield");
    }
    (void)age_invalidate_data_range((uint64_t)(uintptr_t)slot, sizeof(*slot));
    status = slot->status;
    actual = slot->response_size;
    if (actual > response_capacity)
        status = AGE_ECORRUPT;
    else if (actual && response)
        for (i = 0U; i < actual; ++i)
            ((uint8_t *)response)[i] = slot->payload[i];
    if (response_size)
        *response_size = actual;
    slot->state = AGE_IPC_RING_FREE;
    (void)age_clean_data_range((uint64_t)(uintptr_t)&slot->state,
                                 sizeof(slot->state));
    return (int)status;
}

static void age_resident_ipc_selftest(void)
{
    struct age_ipc_info info;
    uint32_t response_size = 0U;
    age_status_t status;

    status = (age_status_t)age_ring_call(
        0U, AGE_IPC_PING, NULL, 0U, NULL, 0U, &response_size);
    age_trace(AGE_BOOT_STAGE_IPC_SELFTEST, (int32_t)status,
                response_size, 0U);
    if (status != AGE_OK)
        return;
    response_size = (uint32_t)sizeof(info);
    status = (age_status_t)age_ring_call(
        1U, AGE_IPC_GET_INFO, NULL, 0U, &info, (uint32_t)sizeof(info),
        &response_size);
    age_trace(AGE_BOOT_STAGE_IPC_SELFTEST, (int32_t)status,
                response_size,
                response_size == (uint32_t)sizeof(info)
                    ? info.runtime_state : 0U);
    if (status != AGE_OK || response_size != (uint32_t)sizeof(info))
        return;
    age_trace(AGE_BOOT_STAGE_IPC_SELFTEST, AGE_BOOT_ERROR_NONE,
                info.arena_size, info.xox_pool_size);
    age_trace(AGE_BOOT_STAGE_IPC_SELFTEST, AGE_BOOT_ERROR_NONE,
                info.module_heap_size, info.abi_version);
}

void age_main(void)
{
    uint64_t kernel_dst = KERNEL_BASE_ADDR;
    const uint8_t *manifest = (const uint8_t *)(uintptr_t)
        (AGE_LOAD_ADDR + AGE_FIRMWARE_OUTER_SIZE);
    const uint8_t *kernel_src = (const uint8_t *)(uintptr_t)KERNEL_BASE_ADDR;
    size_t kernel_size;
    uint64_t kernel_memory_size = 0U;
    uint64_t entry_offset;
    uint64_t kernel_entry;
    uint64_t dtb;
    uint64_t initrd_start;
    uint64_t initrd_end;
    int initrd_present;

    age_zero_bss();
    age_trace(AGE_BOOT_STAGE_INNER_ENTRY, AGE_BOOT_ERROR_NONE,
                dtb_addr_from_abl, KERNEL_BASE_ADDR);
    /*
     * The kernel is already at the address it runs from, so its extent has to be
     * taken from the Image header it carries rather than from a file length.
     */
    kernel_size = (size_t)age_load_le64(kernel_src + 16U);
    if (kernel_size < AGE_ARM64_IMAGE_HEADER_SIZE ||
        kernel_size > MAX_KERNEL_SIZE || kernel_size > KERNEL_REGION_SIZE)
        age_fail(AGE_BOOT_ERROR_KERNEL_IMAGE,
                   kernel_size, MAX_KERNEL_SIZE);

    if (age_kernel_entry_offset(kernel_src, kernel_size, &entry_offset) != 0)
        age_fail(AGE_BOOT_ERROR_KERNEL_IMAGE,
                   (uint64_t)kernel_src, kernel_size);
    if (age_kernel_memory_size(kernel_src, kernel_size,
                                 &kernel_memory_size) != 0 ||
        kernel_memory_size > MAX_KERNEL_SIZE ||
        kernel_memory_size > KERNEL_REGION_SIZE)
        age_fail(AGE_BOOT_ERROR_KERNEL_IMAGE,
                   kernel_size, kernel_memory_size);
    if (entry_offset >= kernel_size)
        age_fail(AGE_BOOT_ERROR_KERNEL_IMAGE,
                   entry_offset, kernel_size);

    if (age_range_end(kernel_dst, entry_offset, &kernel_entry) != 0)
        age_fail(AGE_BOOT_ERROR_KERNEL_IMAGE,
                   kernel_dst, entry_offset);
    age_trace(AGE_BOOT_STAGE_KERNEL_VALIDATED, AGE_BOOT_ERROR_NONE,
                kernel_size, kernel_memory_size);

    dtb = dtb_addr_from_abl;
    if (!age_valid_dtb_address(dtb) ||
        age_address_in_range(dtb, kernel_dst, kernel_memory_size) ||
        age_fdt_find_initrd((const void *)dtb, AGE_DTB_CAPACITY,
                              &initrd_start, &initrd_end,
                              &initrd_present) != 0)
        age_fail(AGE_BOOT_ERROR_DTB_INVALID, dtb,
                   kernel_memory_size);
    if (initrd_present &&
        age_ranges_overlap(initrd_start, initrd_end - initrd_start,
                             kernel_dst, kernel_memory_size))
        age_fail(AGE_BOOT_ERROR_INITRD_COLLISION,
                   initrd_start, initrd_end);

    /*
     * The entry branch still points at AGE; put the instruction it replaced back
     * before Linux starts executing from the same address.
     */
    {
        uint32_t hook_word = age_load_le32(
            manifest + AGE_FIRMWARE_KERNEL_HOOK_WORD_OFFSET);
        uint32_t hook_offset = age_load_le32(
            manifest + AGE_FIRMWARE_KERNEL_HOOK_OFFSET_OFFSET);

        if ((hook_offset != 0U && hook_offset != 4U) ||
            (hook_offset & 3U) != 0U)
            age_fail(AGE_BOOT_ERROR_KERNEL_IMAGE, hook_offset, 0U);
        *(volatile uint32_t *)(uintptr_t)(kernel_dst + hook_offset) =
            hook_word;
        if (age_sync_instruction_range(kernel_dst,
                AGE_ARM64_IMAGE_HEADER_SIZE) != 0)
            age_fail(AGE_BOOT_ERROR_CACHE_MAINTENANCE,
                       kernel_dst, hook_offset);
    }
    age_trace(AGE_BOOT_STAGE_KERNEL_COPIED, AGE_BOOT_ERROR_NONE,
                kernel_dst, kernel_memory_size);

    age_linux_boot.entry = kernel_entry;
    age_linux_boot.dtb = dtb;
    age_linux_boot.armed = 1;

    age_start_resident(dtb);

    age_resident_ipc_selftest();

#if AGE_STANDALONE
    /*
     * Standalone build: stay in AGE.  The resident keeps the other CPU and
     * serves the control ring; the boot CPU parks here instead of entering
     * Linux, so nothing at run time needs a Linux payload.
     */
    age_trace(AGE_BOOT_STAGE_STANDALONE_HOLD, AGE_BOOT_ERROR_NONE, 0U, 0U);
    age_halt();
#else
    age_trace(AGE_BOOT_STAGE_LINUX_HANDOFF, AGE_BOOT_ERROR_NONE,
                kernel_entry, dtb);

    age_enter_linux(kernel_entry, dtb);
#endif
}
