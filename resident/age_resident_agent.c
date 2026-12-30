#include "age/resident.h"

static void age_agent_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size--)
        *bytes++ = 0;
}

static void age_agent_copy(void *destination, const void *source, size_t size)
{
    uint8_t *output = destination;
    const uint8_t *input = source;

    while (size--)
        *output++ = *input++;
}

static uint64_t age_agent_next_id(
    volatile struct age_agent_mailbox *mailbox)
{
    uint64_t sequence = mailbox->command_sequence + 1U;

    if (!sequence)
        sequence = 1U;
    return sequence;
}

void age_resident_agent_init(struct age_resident *resident)
{
    volatile struct age_agent_mailbox *mailbox;

    if (!resident)
        return;
    mailbox = (volatile struct age_agent_mailbox *)AGE_AGENT_MAILBOX_ADDR;
    resident->agent_mailbox = mailbox;
    age_agent_zero((void *)mailbox, sizeof(*mailbox));
    mailbox->magic = AGE_AGENT_MAGIC;
    mailbox->version_major = age_version_major(AGE_AGENT_ABI_VERSION);
    mailbox->version_minor = age_version_minor(AGE_AGENT_ABI_VERSION);
    mailbox->struct_size = sizeof(*mailbox);
    mailbox->command_sequence = 0U;
    mailbox->response_sequence = 0U;
    age_agent_state_store(mailbox, AGE_AGENT_IDLE);
}

age_status_t age_resident_agent_resolve(
    struct age_resident *resident,
    const struct age_agent_command *command,
    struct age_agent_response *response)
{
    volatile struct age_agent_mailbox *mailbox;
    struct age_agent_command request;
    uint64_t command_id;
    uint64_t deadline;
    uint32_t expected;

    if (!resident || !resident->agent_mailbox || !command || !response ||
        command->abi_version != AGE_AGENT_ABI_VERSION ||
        !command->module_name[0])
        return AGE_EINVAL;
    if (command->type != AGE_AGENT_RESOLVE_MODULE &&
        command->type != AGE_AGENT_REFRESH_MODULE)
        return AGE_EINVAL;
    mailbox = resident->agent_mailbox;
    if (!age_agent_mailbox_valid((const struct age_agent_mailbox *)mailbox))
        return AGE_ECORRUPT;
    expected = AGE_AGENT_IDLE;
    if (!age_agent_state_compare_exchange(mailbox, &expected,
                                            AGE_AGENT_BUSY))
        return AGE_EBUSY;
    request = *command;
    command_id = age_agent_next_id(mailbox);
    request.command_id = command_id;
    age_agent_copy((void *)&mailbox->command, &request, sizeof(request));
    __atomic_store_n(&mailbox->command_sequence, command_id, __ATOMIC_RELEASE);
    age_agent_state_store(mailbox, AGE_AGENT_COMMAND_READY);
    deadline = age_resident_add_u64_public(
        age_resident_now(resident), AGE_AGENT_TIMEOUT_NS);
    for (;;) {
        uint32_t state = age_agent_state_load(mailbox);

        if (state == AGE_AGENT_RESPONSE_READY) {
            struct age_agent_response candidate;

            age_agent_copy(&candidate, (const void *)&mailbox->response,
                             sizeof(candidate));
            if (candidate.command_id != command_id) {
                expected = AGE_AGENT_RESPONSE_READY;
                (void)age_agent_state_compare_exchange(
                    mailbox, &expected, AGE_AGENT_IDLE);
                return AGE_ECORRUPT;
            }
            *response = candidate;
            expected = AGE_AGENT_RESPONSE_READY;
            if (!age_agent_state_compare_exchange(
                    mailbox, &expected, AGE_AGENT_IDLE))
                return AGE_EBUSY;
            return candidate.status;
        }
        if (state != AGE_AGENT_COMMAND_READY &&
            state != AGE_AGENT_BUSY)
            return AGE_ECORRUPT;
        if (age_resident_now(resident) >= deadline) {
            if (state == AGE_AGENT_COMMAND_READY) {
                expected = AGE_AGENT_COMMAND_READY;
                if (age_agent_state_compare_exchange(
                        mailbox, &expected, AGE_AGENT_IDLE))
                    return AGE_ETIMEOUT;
            }
            return AGE_EBUSY;
        }
        age_resident_pause(resident);
    }
}
