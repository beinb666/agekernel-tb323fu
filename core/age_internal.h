#ifndef AGE_INTERNAL_H
#define AGE_INTERNAL_H

#include "age/core.h"

#define AGE_LEDGER_MAGIC 0x4C454741U
#define AGE_LEDGER_VERSION 1U
#define AGE_CRASH_MAGIC 0x48535243U

struct age_spinlock {
    uint8_t value;
};

struct age_module_slot {
    bool in_use;
    uint32_t state;
    age_module_id_t id;
    uint64_t watchdog_timeout_ns;
    uint64_t last_heartbeat_ns;
    struct age_module_descriptor descriptor;
};

struct age_patch_layer {
    age_patch_id_t patch_id;
    age_module_id_t patch_module;
    uint32_t mode;
    int32_t priority;
    age_patch_fn implementation;
    void *implementation_context;
};

struct age_method_slot {
    bool in_use;
    uint32_t method_id;
    uint64_t generation;
    age_method_fn implementation;
    void *implementation_context;
    struct age_patch_layer *layers;
    uint32_t layer_count;
};

struct age_service_slot {
    bool in_use;
    uint32_t slot_generation;
    age_module_id_t provider_module;
    struct age_service_descriptor descriptor;
    struct age_method_slot *methods;
    uint32_t method_count;
    char name[AGE_SERVICE_NAME_MAX];
    char description[AGE_SERVICE_DESC_MAX];
};

struct age_service_snapshot {
    bool valid;
    bool existed;
    age_module_id_t provider_module;
    struct age_service_descriptor descriptor;
    uint32_t method_count;
    uint32_t method_capacity;
    struct age_method_descriptor *methods;
};

struct age_patch_record {
    bool in_use;
    age_patch_id_t patch_id;
    age_module_id_t patch_module;
    struct age_patch_manifest manifest;
    uint32_t operation_count;
};

struct age_execution_frame {
    age_module_id_t caller_module;
    age_module_id_t provider_module;
    age_patch_id_t patch_id;
    struct age_uuid service_uuid;
    uint32_t method_id;
    uint64_t generation;
    uint64_t entry_time_ns;
};

struct age_execution_state {
    uint32_t depth;
    struct age_execution_frame *frames;
};

enum age_async_slot_state {
    AGE_ASYNC_FREE = 0,
    AGE_ASYNC_QUEUED,
    AGE_ASYNC_CLAIMED,
    AGE_ASYNC_COMPLETE,
};

struct age_async_slot {
    uint32_t state;
    uint32_t generation;
    age_async_ticket_t ticket;
    struct age_uuid service_uuid;
    uint32_t interface_version;
    uint32_t method_id;
    uint32_t service_slot;
    uint32_t service_generation;
    age_module_id_t consumer_module;
    age_module_id_t provider_module;
    age_status_t call_status;
    uint32_t priority;
    uint32_t claimed_worker;
    uint64_t enqueue_sequence;
    size_t request_size;
    size_t response_capacity;
    size_t response_size;
    uint8_t *request;
    uint8_t *response;
};

struct age_scheduler_state {
    uint32_t policy;
    uint32_t worker_count;
    uint32_t claim_cursor;
    uint32_t reserved;
    uint64_t enqueue_sequence;
};

enum age_thread_action {
    AGE_THREAD_ACTION_NONE = 0,
    AGE_THREAD_ACTION_YIELD,
    AGE_THREAD_ACTION_SLEEP,
    AGE_THREAD_ACTION_WAIT,
    AGE_THREAD_ACTION_EXIT,
};

struct age_thread_slot {
    bool in_use;
    uint32_t generation;
    age_thread_id_t id;
    age_process_id_t process_id;
    age_module_id_t owner_module;
    uint32_t state;
    uint32_t priority;
    uintptr_t entry;
    uintptr_t user_context;
    uint64_t run_count;
    uint64_t enqueue_sequence;
    uint64_t wake_deadline_ns;
    uint64_t wait_key;
    uint32_t requested_action;
    age_status_t requested_status;
    age_status_t last_status;
};

struct age_process_scheduler_state {
    uint64_t enqueue_sequence;
    age_thread_id_t current_thread;
};

struct age_boot_ledger {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t checksum;
    uint64_t generation;
    uint32_t boot_stable;
    uint32_t active_patch_count;
    uint32_t quarantine_count;
    uint32_t last_patch_valid;
    struct age_identity last_patch;
    struct age_identity active_patches[AGE_LEDGER_MAX_ENTRIES];
    struct age_identity quarantine[AGE_LEDGER_MAX_ENTRIES];
};

struct age_crash_capsule {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t checksum;
    uint64_t timestamp_ns;
    struct age_fault_report fault;
    struct age_execution_frame frame;
    struct age_identity module_identity;
    struct age_identity patch_identity;
};

struct age_core {
    struct age_host_ops host;
    struct age_core_config config;
    struct age_spinlock management_lock;
    struct age_spinlock async_lock;
    struct age_spinlock process_lock;
    uint64_t dispatch_epoch;
    uint64_t inflight_calls;
    uint32_t panic_active;
    uint64_t lock_timeouts;
    age_module_id_t next_module_id;
    age_patch_id_t next_patch_id;

    struct age_module_slot *modules;
    struct age_service_slot *services;
    struct age_method_slot *methods;
    struct age_patch_layer *layers;
    struct age_patch_record *patches;
    struct age_execution_state *execution;
    struct age_execution_frame *frames;
    struct age_async_slot *async_slots;
    uint8_t *async_request_storage;
    uint8_t *async_response_storage;
    struct age_scheduler_state scheduler;
    struct age_thread_slot *threads;
    struct age_process_scheduler_state process_scheduler;
    struct age_boot_ledger ledger;
};

void *age_memset(void *destination, int value, size_t size);
void *age_memcpy(void *destination, const void *source, size_t size);
int age_memcmp(const void *left, const void *right, size_t size);
size_t age_strnlen(const char *string, size_t maximum);

bool age_uuid_equal(const struct age_uuid *left,
                      const struct age_uuid *right);
bool age_identity_equal(const struct age_identity *left,
                          const struct age_identity *right);

age_status_t age_lock(struct age_core *core,
                          struct age_spinlock *lock);
void age_unlock(struct age_spinlock *lock);
age_status_t age_dispatch_enter(struct age_core *core,
                                    uint64_t *epoch_out);
void age_dispatch_leave(struct age_core *core);
age_status_t age_dispatch_quiesce(struct age_core *core,
                                      uint64_t *epoch_out);
void age_dispatch_resume(struct age_core *core, uint64_t epoch);

struct age_module_slot *age_find_module(struct age_core *core,
                                            age_module_id_t module_id);
struct age_service_slot *age_find_service(
    struct age_core *core,
    const struct age_uuid *uuid,
    uint16_t interface_major,
    uint32_t *slot_out);
struct age_method_slot *age_find_method(struct age_service_slot *service,
                                            uint32_t method_id);
struct age_patch_record *age_find_patch(struct age_core *core,
                                            age_patch_id_t patch_id);

uint64_t age_now(struct age_core *core);
void age_log_message(struct age_core *core, uint32_t level,
                       const char *message);

age_status_t age_ledger_load(struct age_core *core);
age_status_t age_ledger_save(struct age_core *core);
bool age_ledger_quarantined(struct age_core *core,
                              const struct age_identity *identity);
age_status_t age_ledger_add_quarantine(
    struct age_core *core,
    const struct age_identity *identity);
age_status_t age_ledger_add_active_patch(
    struct age_core *core,
    const struct age_identity *identity);
void age_ledger_remove_active_patch(
    struct age_core *core,
    const struct age_identity *identity);

struct age_execution_frame *age_execution_push(
    struct age_core *core,
    const struct age_service_ref *service_ref,
    const struct age_service_slot *service,
    const struct age_method_slot *method,
    uint32_t *slot_out);
void age_execution_pop(struct age_core *core, uint32_t slot);
struct age_execution_frame *age_execution_current(struct age_core *core,
                                                       uint32_t *slot_out);
bool age_execution_active(struct age_core *core);
bool age_async_service_busy(struct age_core *core,
                              uint32_t service_slot,
                              uint32_t service_generation);
age_status_t age_async_cancel_service(struct age_core *core,
                                          uint32_t service_slot,
                                          uint32_t service_generation);
void age_scheduler_init(struct age_core *core);
uint64_t age_scheduler_enqueue_locked(struct age_core *core);
age_status_t age_scheduler_claim_locked(struct age_core *core,
                                            uint32_t worker_id,
                                            uint32_t *slot_index_out);
age_status_t age_scheduler_configure_workers(struct age_core *core,
                                                 uint32_t worker_count);
bool age_process_owner_busy(struct age_core *core,
                              age_module_id_t owner_module);
age_status_t age_service_handover(
    struct age_core *core,
    age_module_id_t previous_provider,
    age_module_id_t next_provider,
    const struct age_service_descriptor *descriptor,
    const struct age_method_descriptor *methods,
    uint32_t method_count,
    struct age_service_snapshot *snapshot);
age_status_t age_service_restore(
    struct age_core *core,
    age_module_id_t current_provider,
    const struct age_service_snapshot *snapshot);
age_status_t age_patch_remove_module_atomic(
    struct age_core *core,
    age_module_id_t patch_module);

#endif
