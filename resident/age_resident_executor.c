#include "age/resident.h"
#include "age/mmu.h"
#include "age/spinlock.h"
#include "age/xox_link.h"

enum age_resident_memory_origin {
    AGE_RESIDENT_MEMORY_NONE = 0,
    AGE_RESIDENT_MEMORY_PAGE_POOL,
    AGE_RESIDENT_MEMORY_ARENA,
};

struct age_resident_mapping {
    struct age_resident_mapping *next;
    struct age_resident *resident;
    uint8_t *text;
    uint8_t *rodata;
    uint8_t *data;
    size_t text_size;
    size_t rodata_size;
    size_t data_size;
    size_t text_span;
    size_t rodata_span;
    size_t data_span;
    uint8_t text_origin;
    uint8_t rodata_origin;
    uint8_t data_origin;
    uint64_t entry_offset;
    uint64_t watchdog_timeout_ns;
    age_module_id_t module_id;
    struct age_service_ref *imports;
    uint32_t import_count;
    bool linked;
};

#define AGE_RESIDENT_STACK_CANARY 0xa0761d6478bd642fULL

static bool age_resident_mapping_lock(struct age_resident *resident)
{
    if (!age_bounded_lock_acquire(&resident->mapping_lock,
                                    AGE_LOCK_SPIN_LIMIT)) {
        __atomic_fetch_add(&resident->module_lock_timeouts, 1U,
                           __ATOMIC_RELAXED);
        age_resident_log_message(
            resident, 4U, "lock: module mapping acquisition timed out");
        return false;
    }
    return true;
}

static void age_resident_mapping_unlock(struct age_resident *resident)
{
    age_bounded_lock_release(&resident->mapping_lock);
}

static struct age_resident_mapping *age_resident_mapping_find(
    struct age_resident *resident,
    age_module_id_t module_id)
{
    struct age_resident_mapping *mapping;

    for (mapping = resident->mappings; mapping; mapping = mapping->next) {
        if (mapping->module_id == module_id)
            return mapping;
    }
    return NULL;
}

static uint64_t age_resident_stack_canary(
    const struct age_resident_execution *execution,
    uint32_t depth)
{
    return AGE_RESIDENT_STACK_CANARY ^ execution->module_id ^
           (uint64_t)execution->stack_low ^
           ((uint64_t)depth << 32);
}

static uint64_t age_resident_executor_time_ns(void)
{
#if defined(__aarch64__)
    uint64_t counter;
    uint64_t frequency;
    uint64_t seconds;
    uint64_t remainder;

    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(counter));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (!frequency)
        return 0;
    seconds = counter / frequency;
    remainder = counter % frequency;
    if (seconds > UINT64_MAX / 1000000000ULL)
        return UINT64_MAX;
    seconds *= 1000000000ULL;
    remainder = (remainder * 1000000000ULL) / frequency;
    return remainder > UINT64_MAX - seconds
        ? UINT64_MAX
        : seconds + remainder;
#else
    return 0;
#endif
}

struct age_resident_link_context {
    struct age_resident_mapping *mapping;
    const struct age_xox_runtime *runtime;
};

static void age_resident_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size--)
        *bytes++ = 0;
}

static void age_resident_copy(void *destination,
                                const void *source,
                                size_t size)
{
    uint8_t *out = destination;
    const uint8_t *in = source;

    while (size--)
        *out++ = *in++;
}

static bool age_resident_size(uint64_t size, size_t *result)
{
    if (!result || size > SIZE_MAX)
        return false;
    *result = (size_t)size;
    return true;
}

static bool age_resident_page_span(size_t size, size_t *span)
{
    if (!span)
        return false;
    if (!size) {
        *span = 0;
        return true;
    }
    if (size > SIZE_MAX - (AGE_PAGE_SIZE - 1U))
        return false;
    *span = (size + AGE_PAGE_SIZE - 1U) &
            ~((size_t)AGE_PAGE_SIZE - 1U);
    return true;
}

static void age_resident_peak(uint64_t *peak, uint64_t value)
{
    uint64_t current = __atomic_load_n(peak, __ATOMIC_RELAXED);

    while (current < value &&
           !__atomic_compare_exchange_n(peak, &current, value, false,
                                        __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
    }
}

static bool age_resident_subtract(uint64_t *counter, uint64_t value)
{
    uint64_t current = __atomic_load_n(counter, __ATOMIC_RELAXED);

    for (;;) {
        uint64_t next = current >= value ? current - value : 0;

        if (__atomic_compare_exchange_n(counter, &current, next, false,
                                        __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED))
            return current >= value;
    }
}

static void *age_resident_segment_alloc(struct age_resident *resident,
                                          size_t span,
                                          uint8_t *origin)
{
    void *address;
    uint64_t borrowed;

    if (!resident || !span || !origin)
        return NULL;
    address = age_page_pool_alloc(&resident->xox_pool, span);
    if (address) {
        *origin = AGE_RESIDENT_MEMORY_PAGE_POOL;
        return address;
    }
    address = age_arena_alloc(&resident->arena, span, AGE_PAGE_SIZE);
    if (!address)
        return NULL;
    *origin = AGE_RESIDENT_MEMORY_ARENA;
    borrowed = __atomic_add_fetch(&resident->xox_arena_borrowed, span,
                                  __ATOMIC_RELAXED);
    age_resident_peak(&resident->xox_arena_borrowed_peak, borrowed);
    if (borrowed == span)
        age_resident_log_message(
            resident, 1U, "memory: XOX allocator borrowing arena");
    return address;
}

static void age_resident_segment_free(struct age_resident *resident,
                                        void *address,
                                        size_t span,
                                        uint8_t origin)
{
    age_status_t status;

    if (!resident || !address || !span)
        return;
    if (origin == AGE_RESIDENT_MEMORY_ARENA) {
        status = age_arena_free(&resident->arena, address);
        if (status == AGE_OK &&
            !age_resident_subtract(&resident->xox_arena_borrowed, span)) {
            __atomic_fetch_add(&resident->arena.corruption_events, 1U,
                               __ATOMIC_RELAXED);
            age_resident_log_message(
                resident, 4U, "memory: arena borrow accounting underflow");
        }
        return;
    }
    if (origin == AGE_RESIDENT_MEMORY_PAGE_POOL)
        (void)age_page_pool_free(&resident->xox_pool, address, span);
}

static void age_resident_mapping_free(struct age_resident_mapping *mapping)
{
    struct age_resident *resident;
    struct age_resident_mapping **cursor;

    if (!mapping)
        return;
    resident = mapping->resident;
    if (mapping->module_id) {
        if (!age_resident_mapping_lock(resident)) {
            age_resident_log_message(
                resident, 4U,
                "execution: mapping retained after lock timeout");
            return;
        }
        cursor = &resident->mappings;
        while (*cursor && *cursor != mapping)
            cursor = &(*cursor)->next;
        if (*cursor == mapping)
            *cursor = mapping->next;
        mapping->next = NULL;
        mapping->module_id = 0;
        age_resident_mapping_unlock(resident);
    }
    if (mapping->text)
        (void)age_mmu_protect(mapping->text, mapping->text_span,
                                AGE_MMU_RW_NX);
    if (mapping->rodata)
        (void)age_mmu_protect(mapping->rodata, mapping->rodata_span,
                                AGE_MMU_RW_NX);
    if (mapping->data)
        (void)age_mmu_protect(mapping->data, mapping->data_span,
                                AGE_MMU_RW_NX);
    age_resident_memory_free(
        mapping->resident, mapping->imports,
        (size_t)mapping->import_count * sizeof(*mapping->imports));
    age_resident_segment_free(mapping->resident, mapping->data,
                                mapping->data_span, mapping->data_origin);
    age_resident_segment_free(mapping->resident, mapping->rodata,
                                mapping->rodata_span,
                                mapping->rodata_origin);
    age_resident_segment_free(mapping->resident, mapping->text,
                                mapping->text_span, mapping->text_origin);
    age_resident_memory_free(mapping->resident, mapping, sizeof(*mapping));
}

static age_status_t age_resident_map(
    void *context,
    const struct age_xox_image_view *image,
    struct age_xox_mapping *mapping_out)
{
    struct age_resident *resident = context;
    struct age_resident_mapping *mapping;
    uint64_t writable_size;

    if (!resident || !image || !image->header || !mapping_out ||
        mapping_out->handle)
        return AGE_EINVAL;
    mapping = age_resident_memory_alloc(resident, sizeof(*mapping), 16);
    if (!mapping)
        return AGE_ENOMEM;
    mapping->resident = resident;
    mapping->entry_offset = image->header->entry_offset;
    mapping->watchdog_timeout_ns = image->manifest->watchdog_timeout_ns;
    mapping->import_count = image->header->import_count;
    if (!age_resident_size(image->header->text_size, &mapping->text_size) ||
        !age_resident_size(image->header->rodata_size,
                             &mapping->rodata_size) ||
        image->header->data_size > UINT64_MAX - image->header->bss_size)
        goto corrupt;
    writable_size = image->header->data_size + image->header->bss_size;
    if (!age_resident_size(writable_size, &mapping->data_size) ||
        !age_resident_page_span(mapping->text_size, &mapping->text_span) ||
        !age_resident_page_span(mapping->rodata_size,
                                  &mapping->rodata_span) ||
        !age_resident_page_span(mapping->data_size, &mapping->data_span))
        goto corrupt;
    if (mapping->text_size) {
        mapping->text = age_resident_segment_alloc(
            resident, mapping->text_span, &mapping->text_origin);
        if (!mapping->text)
            goto no_memory;
        age_resident_copy(mapping->text, image->text, mapping->text_size);
    }
    if (mapping->rodata_size) {
        mapping->rodata = age_resident_segment_alloc(
            resident, mapping->rodata_span, &mapping->rodata_origin);
        if (!mapping->rodata)
            goto no_memory;
        age_resident_copy(mapping->rodata, image->rodata,
                            mapping->rodata_size);
    }
    if (mapping->data_size) {
        mapping->data = age_resident_segment_alloc(
            resident, mapping->data_span, &mapping->data_origin);
        if (!mapping->data)
            goto no_memory;
        if (image->header->data_size)
            age_resident_copy(mapping->data, image->data,
                                (size_t)image->header->data_size);
    }
    if (mapping->import_count) {
        mapping->imports = age_resident_memory_alloc(
            resident,
            (size_t)mapping->import_count * sizeof(*mapping->imports), 16);
        if (!mapping->imports)
            goto no_memory;
    }
    mapping_out->handle = mapping;
    return AGE_OK;

corrupt:
    age_resident_mapping_free(mapping);
    return AGE_ECORRUPT;
no_memory:
    age_resident_mapping_free(mapping);
    return AGE_ENOMEM;
}

static age_status_t age_resident_resolve(void *context,
                                             uint32_t symbol_kind,
                                             uint32_t symbol_index,
                                             uintptr_t *value_out)
{
    struct age_resident_link_context *link = context;

    if (!link || !link->mapping || !value_out)
        return AGE_EINVAL;
    if (symbol_kind == AGE_XOX_SYMBOL_IMPORT) {
        if (symbol_index >= link->mapping->import_count)
            return AGE_ECORRUPT;
        *value_out = (uintptr_t)&link->mapping->imports[symbol_index];
        return AGE_OK;
    }
    if (symbol_kind == AGE_XOX_SYMBOL_RUNTIME && symbol_index == 0) {
        *value_out = (uintptr_t)link->runtime;
        return AGE_OK;
    }
    return AGE_ECORRUPT;
}

static void age_resident_sync_instruction(void *address, size_t size)
{
#if defined(__aarch64__)
    uintptr_t start = (uintptr_t)address;
    uintptr_t end = start + size;
    uint64_t ctr;
    uintptr_t line;
    size_t dline;
    size_t iline;

    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    dline = 4U << ((ctr >> 16) & 15U);
    iline = 4U << (ctr & 15U);
    for (line = start & ~(uintptr_t)(dline - 1U); line < end;
         line += dline)
        __asm__ volatile("dc cvau, %0" : : "r"(line) : "memory");
    __asm__ volatile("dsb ish" : : : "memory");
    for (line = start & ~(uintptr_t)(iline - 1U); line < end;
         line += iline)
        __asm__ volatile("ic ivau, %0" : : "r"(line) : "memory");
    __asm__ volatile("dsb ish\nisb" : : : "memory");
#else
    (void)address;
    (void)size;
#endif
}

static age_status_t age_resident_link(
    void *context,
    struct age_xox_mapping *opaque_mapping,
    const struct age_xox_image_view *image,
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id)
{
    struct age_resident_mapping *mapping;
    struct age_resident_link_context link;
    struct age_xox_link_layout layout;
    age_status_t status;
    uint32_t index;

    (void)context;
    if (!opaque_mapping || !opaque_mapping->handle || !image || !runtime ||
        !module_id)
        return AGE_EINVAL;
    mapping = opaque_mapping->handle;
    if (mapping->linked || mapping->import_count != image->header->import_count)
        return AGE_ESTATE;
    for (index = 0; index < mapping->import_count; ++index) {
        status = runtime->service_acquire(
            runtime->context, module_id, &image->imports[index].service_uuid,
            image->imports[index].minimum_version, &mapping->imports[index]);
        if (status != AGE_OK)
            return status;
    }
    layout.text = mapping->text;
    layout.rodata = mapping->rodata;
    layout.data = mapping->data;
    link.mapping = mapping;
    link.runtime = runtime;
    status = age_xox_apply_relocations(image, &layout,
                                         age_resident_resolve, &link);
    if (status != AGE_OK)
        return status;
    age_resident_sync_instruction(mapping->text, mapping->text_size);
    if (mapping->text_span) {
        status = age_mmu_protect(mapping->text, mapping->text_span,
                                   AGE_MMU_RO_X);
        if (status != AGE_OK)
            return status;
    }
    if (mapping->rodata_span) {
        status = age_mmu_protect(mapping->rodata, mapping->rodata_span,
                                   AGE_MMU_RO_NX);
        if (status != AGE_OK) {
            if (mapping->text_span)
                (void)age_mmu_protect(mapping->text, mapping->text_span,
                                        AGE_MMU_RW_NX);
            return status;
        }
    }
    mapping->linked = true;
    if (!age_resident_mapping_lock(mapping->resident)) {
        mapping->linked = false;
        (void)age_mmu_protect(mapping->rodata, mapping->rodata_span,
                                AGE_MMU_RW_NX);
        (void)age_mmu_protect(mapping->text, mapping->text_span,
                                AGE_MMU_RW_NX);
        return AGE_ETIMEOUT;
    }
    if (age_resident_mapping_find(mapping->resident, module_id)) {
        age_resident_mapping_unlock(mapping->resident);
        mapping->linked = false;
        (void)age_mmu_protect(mapping->rodata, mapping->rodata_span,
                                AGE_MMU_RW_NX);
        (void)age_mmu_protect(mapping->text, mapping->text_span,
                                AGE_MMU_RW_NX);
        return AGE_EEXIST;
    }
    mapping->module_id = module_id;
    mapping->next = mapping->resident->mappings;
    mapping->resident->mappings = mapping;
    age_resident_mapping_unlock(mapping->resident);
    return AGE_OK;
}

static void age_resident_unmap(void *context,
                                 struct age_xox_mapping *opaque_mapping)
{
    (void)context;
    if (!opaque_mapping)
        return;
    age_resident_mapping_free(opaque_mapping->handle);
    opaque_mapping->handle = NULL;
}

static age_status_t age_resident_invoke(
    void *context,
    const struct age_xox_mapping *opaque_mapping,
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id,
    uint32_t event,
    const void *payload,
    size_t payload_size)
{
    const struct age_resident_mapping *mapping;
    uintptr_t entry;
    uint64_t arguments[8] = {0};

    (void)context;
    if (!opaque_mapping || !opaque_mapping->handle || !runtime || !module_id)
        return AGE_EINVAL;
    mapping = opaque_mapping->handle;
    if (!mapping->linked || mapping->entry_offset >= mapping->text_size)
        return AGE_ESTATE;
    entry = (uintptr_t)(mapping->text + mapping->entry_offset);
    arguments[0] = (uint64_t)(uintptr_t)runtime;
    arguments[1] = module_id;
    arguments[2] = event;
    arguments[3] = (uint64_t)(uintptr_t)payload;
    arguments[4] = payload_size;
    return age_resident_guarded_invoke(context, module_id, entry,
                                         arguments, 5U);
}

age_status_t age_resident_guarded_invoke(
    struct age_resident *resident,
    age_module_id_t module_id,
    uintptr_t function,
    const uint64_t *arguments,
    uint32_t argument_count)
{
    struct age_resident_execution *execution;
    struct age_resident_execution *parent;
    struct age_resident_mapping *mapping;
    uintptr_t stack_region;
    uintptr_t raw_stack_low;
    uint64_t call_arguments[8] = {0};
    uint64_t canary;
    uint64_t observed_canary;
    uint64_t observed_canary_second;
    uint64_t now;
    uint64_t timeout_ns;
    uint32_t depth;
    uint32_t index;
    age_status_t status;

    if (!resident || !module_id || !function || argument_count > 8U ||
        (argument_count && !arguments))
        return AGE_EINVAL;
    if (!age_resident_mapping_lock(resident))
        return AGE_ETIMEOUT;
    mapping = age_resident_mapping_find(resident, module_id);
    if (!mapping || !mapping->linked ||
        (uintptr_t)mapping->text > UINTPTR_MAX - mapping->text_size ||
        function < (uintptr_t)mapping->text ||
        function >= (uintptr_t)mapping->text + mapping->text_size) {
        age_resident_mapping_unlock(resident);
        return mapping ? AGE_EPERM : AGE_ENOENT;
    }
    timeout_ns = mapping->watchdog_timeout_ns;
    age_resident_mapping_unlock(resident);

    depth = resident->execution_depth;
    if (depth >= AGE_MODULE_EXECUTION_DEPTH) {
        age_resident_log_message(
            resident, 4U, "execution: module call depth exhausted");
        return AGE_ENOSPC;
    }
    for (index = 0; index < argument_count; ++index)
        call_arguments[index] = arguments[index];
    execution = &resident->executions[depth];
    parent = depth ? &resident->executions[depth - 1U] : NULL;
    age_resident_zero(execution, sizeof(*execution));
    stack_region = (uintptr_t)resident->execution_stack_allocation +
                   (uintptr_t)depth *
                       (AGE_MODULE_EXECUTION_STACK_SIZE +
                        2U * AGE_PAGE_SIZE);
    raw_stack_low = stack_region + AGE_PAGE_SIZE;
    age_resident_zero((void *)raw_stack_low,
                        AGE_MODULE_EXECUTION_STACK_SIZE);
    execution->module_id = module_id;
    execution->text_start = (uintptr_t)mapping->text;
    execution->text_end = (uintptr_t)mapping->text + mapping->text_size;
    execution->stack_low = raw_stack_low + 16U;
    execution->stack_top = raw_stack_low +
                           AGE_MODULE_EXECUTION_STACK_SIZE;
    if (timeout_ns) {
        now = age_resident_executor_time_ns();
        execution->deadline_ns = timeout_ns > UINT64_MAX - now
            ? UINT64_MAX
            : now + timeout_ns;
    }
    if (parent && parent->deadline_ns &&
        (!execution->deadline_ns ||
         parent->deadline_ns < execution->deadline_ns))
        execution->deadline_ns = parent->deadline_ns;
    canary = age_resident_stack_canary(execution, depth);
    age_resident_copy((void *)raw_stack_low, &canary, sizeof(canary));
    age_resident_copy((void *)(raw_stack_low + sizeof(canary)), &canary,
                        sizeof(canary));
    resident->execution_depth = depth + 1U;
    __atomic_store_n(&execution->active, 1U, __ATOMIC_RELEASE);
    __atomic_store_n(&age_resident_current_execution, execution,
                     __ATOMIC_RELEASE);
    if (execution->deadline_ns) {
        status = age_timer_arm_deadline(&resident->interrupts,
                                          execution->deadline_ns);
        if (status != AGE_OK) {
            age_status_t timer_status = AGE_OK;

            __atomic_store_n(&execution->active, 0U, __ATOMIC_RELEASE);
            __atomic_store_n(&age_resident_current_execution, parent,
                             __ATOMIC_RELEASE);
            resident->execution_depth = depth;
            age_resident_zero((void *)raw_stack_low,
                                AGE_MODULE_EXECUTION_STACK_SIZE);
            if (parent && parent->deadline_ns)
                timer_status = age_timer_arm_deadline(
                    &resident->interrupts, parent->deadline_ns);
            if (timer_status != AGE_OK) {
                struct age_fault_report fault = {0};

                fault.reason = AGE_FAULT_CORE_INVARIANT;
                fault.suspected_module = parent->module_id;
                age_core_panic(resident->core, &fault);
                return AGE_EPANIC;
            }
            return status;
        }
    }
    status = age_resident_module_call(execution, function, call_arguments);
    age_timer_disarm(&resident->interrupts);
    __atomic_store_n(&execution->active, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&age_resident_current_execution, parent,
                     __ATOMIC_RELEASE);
    resident->execution_depth = depth;

    age_resident_copy(&observed_canary, (const void *)raw_stack_low,
                        sizeof(observed_canary));
    age_resident_copy(&observed_canary_second,
                        (const void *)(raw_stack_low + sizeof(canary)),
                        sizeof(observed_canary_second));
    if (observed_canary != canary || observed_canary_second != canary) {
        __atomic_fetch_add(&resident->module_stack_corruption_events, 1U,
                           __ATOMIC_RELAXED);
        if (!execution->fault.reason) {
            execution->fault.reason = AGE_FAULT_MODULE_EXCEPTION;
            execution->fault.suspected_module = module_id;
            execution->fault.sp = execution->stack_low;
        }
        status = AGE_ECORRUPT;
        age_resident_log_message(
            resident, 4U, "execution: module stack redzone corrupted");
    }
    now = age_resident_executor_time_ns();
    if (!execution->fault.reason && execution->deadline_ns &&
        now > execution->deadline_ns) {
        execution->fault.reason = AGE_FAULT_WATCHDOG_TIMEOUT;
        execution->fault.suspected_module = module_id;
        __atomic_fetch_add(&resident->module_timeout_events, 1U,
                           __ATOMIC_RELAXED);
        status = AGE_ETIMEOUT;
        age_resident_log_message(
            resident, 4U, "execution: module exceeded watchdog deadline");
    } else if (execution->fault.reason == AGE_FAULT_MODULE_EXCEPTION) {
        age_resident_log_message(
            resident, 4U, "execution: module exception recovered");
    } else if (execution->fault.reason == AGE_FAULT_WATCHDOG_TIMEOUT) {
        status = AGE_ETIMEOUT;
        age_resident_log_message(
            resident, 4U, "execution: module preempted by watchdog");
    }
    if (execution->fault.reason) {
        resident->last_module_fault = execution->fault;
        (void)age_module_quarantine(resident->core, module_id,
                                      &execution->fault);
    }
    age_resident_zero((void *)raw_stack_low,
                        AGE_MODULE_EXECUTION_STACK_SIZE);
    if (parent && parent->deadline_ns) {
        age_status_t timer_status = age_timer_arm_deadline(
            &resident->interrupts, parent->deadline_ns);

        if (timer_status != AGE_OK) {
            struct age_fault_report fault = {0};

            fault.reason = AGE_FAULT_CORE_INVARIANT;
            fault.suspected_module = parent->module_id;
            age_core_panic(resident->core, &fault);
            return AGE_EPANIC;
        }
    }
    return status;
}

static age_status_t age_resident_patch(
    void *context,
    const struct age_xox_mapping *opaque_mapping,
    uint64_t function_offset,
    uint64_t context_offset,
    age_patch_fn *implementation_out,
    void **implementation_context_out)
{
    const struct age_resident_mapping *mapping;

    (void)context;
    if (!opaque_mapping || !opaque_mapping->handle || !implementation_out ||
        !implementation_context_out)
        return AGE_EINVAL;
    mapping = opaque_mapping->handle;
    if (!mapping->linked || function_offset >= mapping->text_size ||
        (context_offset != AGE_XOX_CONTEXT_NONE &&
         context_offset >= mapping->data_size))
        return AGE_ECORRUPT;
    *implementation_out = (age_patch_fn)(mapping->text + function_offset);
    *implementation_context_out = context_offset == AGE_XOX_CONTEXT_NONE
        ? NULL
        : mapping->data + context_offset;
    return AGE_OK;
}

static age_status_t age_resident_module_memory_alloc(
    void *context,
    age_module_id_t module_id,
    size_t size,
    size_t alignment,
    void **address_out)
{
    return age_resident_module_alloc(context, module_id, size, alignment,
                                       address_out);
}

static age_status_t age_resident_module_memory_free(
    void *context,
    age_module_id_t module_id,
    void *address,
    size_t size)
{
    return age_resident_module_free(context, module_id, address, size);
}

static age_status_t age_resident_module_memory_release(
    void *context,
    age_module_id_t module_id)
{
    return age_resident_module_release(context, module_id);
}

void age_resident_executor_init(struct age_resident *resident,
                                  struct age_xox_executor_ops *ops)
{
    if (!resident || !ops)
        return;
    *ops = (struct age_xox_executor_ops){0};
    ops->abi_version = AGE_XOX_EXECUTOR_ABI_VERSION;
    ops->struct_size = sizeof(*ops);
    ops->context = resident;
    ops->map = age_resident_map;
    ops->link = age_resident_link;
    ops->unmap = age_resident_unmap;
    ops->invoke = age_resident_invoke;
    ops->resolve_patch = age_resident_patch;
    ops->module_memory_alloc = age_resident_module_memory_alloc;
    ops->module_memory_free = age_resident_module_memory_free;
    ops->module_memory_release = age_resident_module_memory_release;
}
