#ifndef AGE_AGENT_ABI_H
#define AGE_AGENT_ABI_H

#include "age/types.h"

#define AGE_AGENT_ABI_VERSION age_version(1, 0)
#define AGE_AGENT_MAGIC 0x544e4741U
#ifndef AGE_AGENT_MAILBOX_SIZE
#define AGE_AGENT_MAILBOX_SIZE 4096U
#endif
#define AGE_AGENT_NAME_MAX 64U
#define AGE_AGENT_MODULE_MAX 128U
#define AGE_AGENT_BUILD_ID_SIZE 32U
#define AGE_AGENT_TIMEOUT_NS (5ULL * 1000ULL * 1000ULL * 1000ULL)

enum age_agent_state {
    AGE_AGENT_IDLE = 0,
    AGE_AGENT_COMMAND_READY,
    AGE_AGENT_BUSY,
    AGE_AGENT_RESPONSE_READY,
};

enum age_agent_command_type {
    AGE_AGENT_RESOLVE_MODULE = 1,
    AGE_AGENT_REFRESH_MODULE,
    AGE_AGENT_RELEASE_TARGET,
    AGE_AGENT_PING,
};

enum age_agent_flag {
    AGE_AGENT_MATCH_PID = 1U << 0,
    AGE_AGENT_MATCH_PROCESS_NAME = 1U << 1,
    AGE_AGENT_REQUIRE_BUILD_ID = 1U << 2,
};

enum age_agent_response_flag {
    AGE_AGENT_RESPONSE_TARGET_ALIVE = 1U << 0,
    AGE_AGENT_RESPONSE_MODULE_EXECUTABLE = 1U << 1,
};

struct age_agent_command {
    uint64_t command_id;
    uint32_t abi_version;
    uint32_t type;
    uint32_t flags;
    uint32_t pid;
    uint64_t process_start_time;
    char process_name[AGE_AGENT_NAME_MAX];
    char module_name[AGE_AGENT_MODULE_MAX];
    uint8_t expected_build_id[AGE_AGENT_BUILD_ID_SIZE];
};

struct age_agent_response {
    uint64_t command_id;
    uint32_t abi_version;
    age_status_t status;
    uint32_t flags;
    uint32_t pid;
    uint32_t reserved;
    uint64_t process_start_time;
    uint64_t module_base;
    uint64_t module_end;
    uint8_t build_id[AGE_AGENT_BUILD_ID_SIZE];
    uint64_t generation;
    uint64_t timestamp_ns;
};

struct age_agent_mailbox {
    uint32_t magic;
    uint16_t version_major;
    uint16_t version_minor;
    uint32_t struct_size;
    volatile uint32_t state;
    uint32_t reserved;
    uint64_t command_sequence;
    uint64_t response_sequence;
    struct age_agent_command command;
    struct age_agent_response response;
    uint8_t reserved_bytes[AGE_AGENT_MAILBOX_SIZE -
                           40U - sizeof(struct age_agent_command) -
                           sizeof(struct age_agent_response)];
};

_Static_assert(sizeof(struct age_agent_command) == 256U,
               "Arrogance agent command layout changed");
_Static_assert(sizeof(struct age_agent_response) == 104U,
               "Arrogance agent response layout changed");
_Static_assert(sizeof(struct age_agent_mailbox) == AGE_AGENT_MAILBOX_SIZE,
               "Arrogance agent mailbox must occupy one page");

static inline bool age_agent_mailbox_valid(
    const struct age_agent_mailbox *mailbox)
{
    return mailbox && mailbox->magic == AGE_AGENT_MAGIC &&
           mailbox->version_major == age_version_major(AGE_AGENT_ABI_VERSION) &&
           mailbox->version_minor == age_version_minor(AGE_AGENT_ABI_VERSION) &&
           mailbox->struct_size == sizeof(*mailbox);
}

static inline uint32_t age_agent_state_load(
    const volatile struct age_agent_mailbox *mailbox)
{
    return __atomic_load_n(&mailbox->state, __ATOMIC_ACQUIRE);
}

static inline void age_agent_state_store(
    volatile struct age_agent_mailbox *mailbox,
    uint32_t state)
{
    __atomic_store_n(&mailbox->state, state, __ATOMIC_RELEASE);
}

static inline bool age_agent_state_compare_exchange(
    volatile struct age_agent_mailbox *mailbox,
    uint32_t *expected,
    uint32_t desired)
{
    return __atomic_compare_exchange_n(&mailbox->state, expected, desired,
                                       false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

#endif
