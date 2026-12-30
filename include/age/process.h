#ifndef AGE_PROCESS_H
#define AGE_PROCESS_H

#include "age/types.h"

#define AGE_PROCESS_INTERFACE_VERSION (1U << 16)
#define AGE_THREAD_PRIORITY_MAX 7U

#define AGE_PROCESS_INTERFACE_UUID_INIT                                \
    {{0x72U, 0x67U, 0x31U, 0xaeU, 0x9aU, 0x65U, 0x44U, 0xe8U,          \
      0x95U, 0x8bU, 0xb3U, 0x64U, 0xe0U, 0x76U, 0x22U, 0x19U}}

typedef uint64_t age_process_id_t;
typedef uint64_t age_thread_id_t;

enum age_process_state {
    AGE_PROCESS_ACTIVE = 1,
};

enum age_thread_state {
    AGE_THREAD_RUNNABLE = 1,
    AGE_THREAD_RUNNING,
    AGE_THREAD_BLOCKED,
    AGE_THREAD_SLEEPING,
    AGE_THREAD_STOPPED,
};

struct age_process_info {
    age_process_id_t process_id;
    age_module_id_t owner_module;
    uint32_t state;
    uint32_t thread_count;
};

struct age_thread_info {
    age_thread_id_t thread_id;
    age_process_id_t process_id;
    age_module_id_t owner_module;
    uint32_t state;
    uint32_t priority;
    uintptr_t entry;
    uintptr_t user_context;
    uint64_t run_count;
    uint64_t wake_deadline_ns;
    uint64_t wait_key;
    age_status_t last_status;
    uint32_t reserved;
};

typedef age_status_t (*age_thread_entry_fn)(
    age_thread_id_t thread_id,
    uintptr_t user_context,
    uint64_t run_count);

struct age_process_ops_v1 {
    uint32_t abi_version;
    uint32_t struct_size;
    age_status_t (*process_self)(void *context,
                                   age_process_id_t *process_out);
    age_status_t (*process_info)(void *context,
                                   age_process_id_t process,
                                   struct age_process_info *info_out);
    age_status_t (*thread_create)(void *context,
                                    uintptr_t entry,
                                    uintptr_t user_context,
                                    uint32_t priority,
                                    age_thread_id_t *thread_out);
    age_status_t (*thread_info)(void *context,
                                  age_thread_id_t thread,
                                  struct age_thread_info *info_out);
    age_status_t (*thread_yield)(void *context,
                                   age_thread_id_t thread);
    age_status_t (*thread_sleep)(void *context,
                                   age_thread_id_t thread,
                                   uint64_t delay_ns);
    age_status_t (*thread_park)(void *context,
                                  age_thread_id_t thread,
                                  uint64_t wait_key);
    age_status_t (*thread_unpark)(void *context,
                                    uint64_t wait_key,
                                    uint32_t count,
                                    uint32_t *woken_out);
    age_status_t (*thread_exit)(void *context,
                                  age_thread_id_t thread,
                                  age_status_t status);
    age_status_t (*handle_close)(void *context, uint64_t handle);
};

_Static_assert(sizeof(struct age_process_ops_v1) == 88U,
               "Arrogance process interface ABI changed");

#endif
