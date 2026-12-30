#ifndef AGE_RESIDENT_H
#define AGE_RESIDENT_H

#include "include/age_config.h"
#include "age/arena.h"
#include "age/agent_abi.h"
#include "age/api.h"
#include "age/core.h"
#include "age/exception.h"
#include "age/ipc.h"
#include "age/interrupt.h"
#include "age/physmem.h"
#include "age/trace.h"
#include "age/kernel_profile.h"
#include "age/kernel_task.h"
#include "age/page_pool.h"
#include "age/persist.h"
#include "age/xox_loader.h"

struct age_resident_mapping;

struct age_resident_execution {
    age_module_id_t module_id;
    uintptr_t text_start;
    uintptr_t text_end;
    uintptr_t stack_low;
    uintptr_t stack_top;
    uintptr_t recovery_sp;
    uintptr_t recovery_pc;
    uint64_t deadline_ns;
    struct age_fault_report fault;
    age_status_t result;
    volatile uint32_t active;
    uint32_t deferred_timer_interrupts;
};

_Static_assert(offsetof(struct age_resident_execution, stack_top) == 32U,
               "Arrogance execution stack offset changed");
_Static_assert(offsetof(struct age_resident_execution, recovery_sp) == 40U,
               "Arrogance execution recovery SP offset changed");
_Static_assert(offsetof(struct age_resident_execution, recovery_pc) == 48U,
               "Arrogance execution recovery PC offset changed");
_Static_assert(offsetof(struct age_resident_execution, result) ==
                   AGE_EXECUTION_RESULT_OFFSET,
               "Arrogance execution result offset changed");

struct age_resident {
    struct age_arena arena;
    struct age_page_pool xox_pool;
    struct age_arena module_arena;
    struct age_persist_store persist;
    struct age_platform_info platform;
    struct age_interrupt_controller interrupts;
    struct age_core *core;
    struct age_xox_loader *loader;
    volatile struct age_ipc_region *ipc;
    volatile struct age_agent_mailbox *agent_mailbox;
    struct age_kernel_profile kernel_profile;
    struct age_trace trace;
    struct age_api *api;
    bool kernel_profile_loaded;
    bool trace_initialized;
    age_module_id_t linux_provider_module;
    uint64_t resident_mpidr;
    uint64_t watchdog_deadline;
    uint32_t psci_conduit;
    age_async_ticket_t ipc_async_ticket;
    size_t ipc_async_response_capacity;
    uint64_t log_next_sequence;
    uint64_t core_pool_borrowed;
    uint64_t core_pool_borrowed_peak;
    uint64_t xox_arena_borrowed;
    uint64_t xox_arena_borrowed_peak;
    uint64_t observed_allocation_failures;
    uint64_t observed_invalid_frees;
    uint64_t observed_corruption_events;
    uint64_t observed_lock_timeouts;
    struct age_module_allocation *module_allocations;
    uint32_t module_allocation_capacity;
    uint8_t module_memory_lock;
    uint64_t module_memory_allocated;
    uint64_t module_allocation_failures;
    uint64_t module_invalid_frees;
    uint64_t module_corruption_events;
    uint64_t module_lock_timeouts;
    struct age_resident_mapping *mappings;
    uint8_t mapping_lock;
    void *execution_stack_allocation;
    size_t execution_stack_allocation_size;
    uint32_t execution_depth;
    struct age_resident_execution
        executions[AGE_MODULE_EXECUTION_DEPTH];
    uint64_t module_exception_events;
    uint64_t module_timeout_events;
    uint64_t module_stack_corruption_events;
    uint64_t module_update_events;
    uint64_t module_update_failure_events;
    struct age_fault_report last_module_fault;
    struct age_ipc_log_record log_records[AGE_IPC_LOG_CAPACITY];
};

extern struct age_resident_execution *volatile
    age_resident_current_execution;

void age_resident_run(uint64_t mpidr, uint32_t psci_conduit)
    __attribute__((noreturn));
void age_resident_exception(struct age_exception_frame *frame);
void *age_resident_memory_alloc(struct age_resident *resident,
                                  size_t size,
                                  size_t alignment);
void age_resident_memory_free(struct age_resident *resident,
                                void *address,
                                size_t size);
void age_resident_log_message(struct age_resident *resident,
                                uint32_t level,
                                const char *message);
age_status_t age_resident_module_alloc(struct age_resident *resident,
                                           age_module_id_t module_id,
                                           size_t size,
                                           size_t alignment,
                                           void **address_out);
age_status_t age_resident_module_free(struct age_resident *resident,
                                          age_module_id_t module_id,
                                          void *address,
                                          size_t size);
age_status_t age_resident_module_release(
    struct age_resident *resident,
    age_module_id_t module_id);
void age_resident_executor_init(struct age_resident *resident,
                                  struct age_xox_executor_ops *ops);
age_status_t age_resident_guarded_invoke(
    struct age_resident *resident,
    age_module_id_t module_id,
    uintptr_t function,
    const uint64_t *arguments,
    uint32_t argument_count);
age_status_t age_resident_module_call(
    struct age_resident_execution *execution,
    uintptr_t function,
    const uint64_t *arguments);
age_status_t age_resident_verify_xox(const void *signed_data,
                                         size_t signed_size,
                                         const void *signature,
                                         size_t signature_size,
                                         const struct age_identity *identity);
void age_resident_agent_init(struct age_resident *resident);
age_status_t age_resident_agent_resolve(
    struct age_resident *resident,
    const struct age_agent_command *command,
    struct age_agent_response *response);
uint64_t age_resident_now(struct age_resident *resident);
void age_resident_pause(struct age_resident *resident);
uint64_t age_resident_add_u64_public(uint64_t left, uint64_t right);
age_status_t age_resident_phys_read(void *context,
                                        uint64_t physical,
                                        void *buffer,
                                        size_t size);
age_status_t age_resident_phys_write(void *context,
                                         uint64_t physical,
                                         const void *buffer,
                                         size_t size);
age_status_t age_resident_kernel_profile_install(
    struct age_resident *resident,
    const struct age_kernel_profile *profile);
age_status_t age_resident_process_root(struct age_resident *resident,
                                           uint32_t pid,
                                           uint64_t process_start_time,
                                           uint64_t *root_physical_out);
age_status_t age_resident_api_snapshot_begin(
    void *context, age_module_id_t owner,
    age_object_handle_t *snapshot_out);
age_status_t age_resident_api_snapshot_end(
    void *context, age_module_id_t owner, age_object_handle_t snapshot);
age_status_t age_resident_api_task_open(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    const struct age_task_selector *selector,
    age_object_handle_t *task_out, struct age_task_info *info_out);
age_status_t age_resident_api_task_read(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    void *buffer, size_t size);
age_status_t age_resident_api_task_write(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    const void *buffer, size_t size);
age_status_t age_resident_api_memory_regions(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t task, age_object_handle_t *cursor,
    struct age_memory_region *regions, uint32_t capacity,
    uint32_t *count_out);
age_status_t age_resident_api_module_find(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    const char *name, age_object_handle_t *module_out,
    struct age_module_info *info_out);
age_status_t age_resident_api_module_iterate(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t *cursor, struct age_module_info *modules,
    uint32_t capacity, uint32_t *count_out);
age_status_t age_resident_api_vaddr_to_paddr(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t task, uint64_t virtual_address,
    struct age_page_mapping *mapping_out);
age_status_t age_resident_api_memory_watch(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    const struct age_memory_watch_request *request,
    age_object_handle_t *watch_out);
age_status_t age_resident_api_event_subscribe(
    void *context, age_module_id_t owner,
    const struct age_event_subscription_request *request,
    age_object_handle_t *subscription_out);
age_status_t age_resident_api_event_poll(
    void *context, age_module_id_t owner, age_object_handle_t snapshot,
    age_object_handle_t subscription, struct age_event *events,
    uint32_t capacity, uint32_t *count_out, uint64_t *dropped_out);
age_status_t age_resident_api_handle_close(
    void *context, age_module_id_t owner, age_object_handle_t handle);
void age_resident_api_release_owner(void *context,
                                      age_module_id_t owner);

#endif
