#include "age/trace.h"

static void age_trace_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size--)
        *bytes++ = 0;
}

static bool age_trace_policy_valid(const struct age_trace_policy *policy)
{
    return policy && policy->abi_version == AGE_TRACE_ABI_VERSION &&
           policy->struct_size >= sizeof(*policy) &&
           !(policy->flags & ~AGE_TRACE_KNOWN_POLICY_FLAGS) &&
           policy->max_transfer != 0U;
}

static bool age_trace_backend_valid(const struct age_trace_backend *backend)
{
    return backend && backend->abi_version == AGE_TRACE_ABI_VERSION &&
           backend->struct_size >= sizeof(*backend) && backend->read;
}

static bool age_trace_profile_equal(
    const struct age_kernel_profile *left,
    const struct age_kernel_profile *right)
{
    const uint8_t *left_bytes = (const uint8_t *)left;
    const uint8_t *right_bytes = (const uint8_t *)right;
    size_t index;

    for (index = 0; index < sizeof(*left); ++index) {
        if (left_bytes[index] != right_bytes[index])
            return false;
    }
    return true;
}

static void age_trace_profile_copy(struct age_kernel_profile *destination,
                                     const struct age_kernel_profile *source)
{
    size_t size = source->struct_size;
    const uint8_t *in = (const uint8_t *)source;
    uint8_t *out = (uint8_t *)destination;

    if (size > sizeof(*destination))
        size = sizeof(*destination);
    age_trace_zero(destination, sizeof(*destination));
    while (size--)
        *out++ = *in++;
}

static age_status_t age_trace_check_common(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    size_t size)
{
    const struct age_trace_policy *policy;

    if (!trace || trace->abi_version != AGE_TRACE_ABI_VERSION ||
        trace->struct_size < sizeof(*trace) || !trace->backend.read)
        return AGE_EINVAL;
    policy = &trace->policy;
    if (!age_trace_policy_valid(policy))
        return AGE_EINVAL;
    if ((policy->flags & AGE_TRACE_REQUIRE_PROFILE) &&
        !trace->profile_loaded)
        return AGE_ESTATE;
    if ((policy->flags & AGE_TRACE_LIMIT_TRANSFER) &&
        size > policy->max_transfer)
        return AGE_ENOSPC;
    if (policy->flags & AGE_TRACE_REQUIRE_SNAPSHOT) {
        if (!snapshot || snapshot->abi_version != AGE_TRACE_ABI_VERSION ||
            snapshot->struct_size < sizeof(*snapshot) ||
            !(snapshot->flags & AGE_TRACE_SNAPSHOT_ACTIVE) ||
            snapshot->epoch != trace->epoch)
            return AGE_ESTALE;
    } else if (snapshot &&
               (snapshot->abi_version != AGE_TRACE_ABI_VERSION ||
                snapshot->struct_size < sizeof(*snapshot) ||
                !(snapshot->flags & AGE_TRACE_SNAPSHOT_ACTIVE) ||
                snapshot->epoch != trace->epoch)) {
        return AGE_ESTALE;
    }
    if (snapshot && (snapshot->flags & AGE_TRACE_SNAPSHOT_LIVE_EPOCH) &&
        (!trace->backend.live_epoch ||
         trace->backend.live_epoch(trace->backend.context) !=
             snapshot->live_epoch)) {
        return AGE_ESTALE;
    }
    return AGE_OK;
}

static age_status_t age_trace_check_physical(
    const struct age_trace *trace,
    uint64_t physical,
    size_t size)
{
    uint64_t end;

    if (physical > UINT64_MAX - size)
        return AGE_EINVAL;
    end = physical + size;
    if ((trace->policy.flags & AGE_TRACE_REQUIRE_PHYS_RANGE) &&
        (!trace->profile_loaded || physical < trace->profile.physical_start ||
         end > trace->profile.physical_end))
        return AGE_EINVAL;
    return AGE_OK;
}

void age_trace_default_policy(struct age_trace_policy *policy)
{
    if (!policy)
        return;
    age_trace_zero(policy, sizeof(*policy));
    policy->abi_version = AGE_TRACE_ABI_VERSION;
    policy->struct_size = sizeof(*policy);
    policy->flags = AGE_TRACE_REQUIRE_PROFILE |
                    AGE_TRACE_REQUIRE_PHYS_RANGE |
                    AGE_TRACE_LIMIT_TRANSFER;
    policy->max_transfer = AGE_TRACE_DEFAULT_MAX_TRANSFER;
}

age_status_t age_trace_init(struct age_trace *trace,
                                const struct age_trace_backend *backend,
                                const struct age_trace_policy *policy,
                                const struct age_kernel_profile *profile)
{
    struct age_trace_policy default_policy;

    if (!trace || !age_trace_backend_valid(backend))
        return AGE_EINVAL;
    if (policy) {
        if (!age_trace_policy_valid(policy))
            return AGE_EINVAL;
    } else {
        age_trace_default_policy(&default_policy);
        policy = &default_policy;
    }
    if ((policy->flags & AGE_TRACE_ALLOW_PHYS_WRITE) && !backend->write)
        return AGE_EINVAL;
    age_trace_zero(trace, sizeof(*trace));
    trace->abi_version = AGE_TRACE_ABI_VERSION;
    trace->struct_size = sizeof(*trace);
    trace->policy = *policy;
    trace->backend = *backend;
    trace->epoch = 1U;
    if (profile)
        return age_trace_profile_install(trace, profile);
    if (policy->flags & AGE_TRACE_REQUIRE_PROFILE)
        return AGE_EINVAL;
    return AGE_OK;
}

age_status_t age_trace_set_policy(struct age_trace *trace,
                                      const struct age_trace_policy *policy)
{
    if (!trace || !age_trace_policy_valid(policy))
        return AGE_EINVAL;
    if ((policy->flags & AGE_TRACE_ALLOW_PHYS_WRITE) &&
        !trace->backend.write)
        return AGE_EINVAL;
    trace->policy = *policy;
    ++trace->epoch;
    return AGE_OK;
}

age_status_t age_trace_profile_install(
    struct age_trace *trace,
    const struct age_kernel_profile *profile)
{
    struct age_kernel_profile normalized;

    if (!trace || !profile ||
        age_kernel_profile_validate(profile) != AGE_OK)
        return AGE_EINVAL;
    age_trace_profile_copy(&normalized, profile);
    if (trace->profile_loaded &&
        !(trace->policy.flags & AGE_TRACE_ALLOW_PROFILE_REPLACE)) {
        return age_trace_profile_equal(&trace->profile, &normalized)
                   ? AGE_OK
                   : AGE_EBUSY;
    }
    trace->profile = normalized;
    trace->profile_loaded = 1U;
    ++trace->epoch;
    return AGE_OK;
}

age_status_t age_trace_snapshot_begin(
    struct age_trace *trace,
    struct age_trace_snapshot *snapshot)
{
    if (!trace || !snapshot)
        return AGE_EINVAL;
    if (trace->abi_version != AGE_TRACE_ABI_VERSION ||
        trace->struct_size < sizeof(*trace) || !trace->backend.read ||
        !age_trace_policy_valid(&trace->policy))
        return AGE_EINVAL;
    if ((trace->policy.flags & AGE_TRACE_REQUIRE_PROFILE) &&
        !trace->profile_loaded)
        return AGE_ESTATE;
    age_trace_zero(snapshot, sizeof(*snapshot));
    snapshot->abi_version = AGE_TRACE_ABI_VERSION;
    snapshot->struct_size = sizeof(*snapshot);
    snapshot->epoch = trace->epoch;
    snapshot->profile_version = trace->profile.version;
    snapshot->flags = AGE_TRACE_SNAPSHOT_ACTIVE;
    snapshot->kernel_root_pa = trace->profile.kernel_root_pa;
    if (trace->backend.live_epoch) {
        snapshot->live_epoch =
            trace->backend.live_epoch(trace->backend.context);
        snapshot->flags |= AGE_TRACE_SNAPSHOT_LIVE_EPOCH;
    } else {
        snapshot->flags |= AGE_TRACE_SNAPSHOT_BEST_EFFORT;
    }
    return AGE_OK;
}

age_status_t age_trace_snapshot_end(
    const struct age_trace *trace,
    struct age_trace_snapshot *snapshot)
{
    age_status_t status;

    if (!snapshot)
        return AGE_EINVAL;
    status = age_trace_check_common(trace, snapshot, 0U);
    snapshot->flags &= ~AGE_TRACE_SNAPSHOT_ACTIVE;
    return status;
}

struct age_trace_walk_context {
    const struct age_trace *trace;
    const struct age_trace_snapshot *snapshot;
};

static age_status_t age_trace_walk_read(void *context,
                                            uint64_t physical,
                                            void *buffer,
                                            size_t size)
{
    const struct age_trace_walk_context *walk = context;

    if (!walk)
        return AGE_EINVAL;
    return age_trace_phys_read(walk->trace, walk->snapshot, physical,
                                 buffer, size);
}

age_status_t age_trace_phys_read(const struct age_trace *trace,
                                     const struct age_trace_snapshot *snapshot,
                                     uint64_t physical,
                                     void *buffer,
                                     size_t size)
{
    age_status_t status;

    status = age_trace_check_common(trace, snapshot, size);
    if (status != AGE_OK || (!buffer && size))
        return status != AGE_OK ? status : AGE_EINVAL;
    status = age_trace_check_physical(trace, physical, size);
    if (status != AGE_OK || !size)
        return status;
    return trace->backend.read(trace->backend.context, physical, buffer, size);
}

age_status_t age_trace_phys_write(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t physical,
    const void *buffer,
    size_t size)
{
    age_status_t status;

    status = age_trace_check_common(trace, snapshot, size);
    if (status != AGE_OK || (!buffer && size))
        return status != AGE_OK ? status : AGE_EINVAL;
    if (!(trace->policy.flags & AGE_TRACE_ALLOW_PHYS_WRITE) ||
        !trace->backend.write)
        return AGE_EPERM;
    status = age_trace_check_physical(trace, physical, size);
    if (status != AGE_OK || !size)
        return status;
    return trace->backend.write(trace->backend.context, physical, buffer, size);
}

age_status_t age_trace_translate(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t root_physical,
    uint64_t virtual_address,
    struct age_arm64_translation *translation)
{
    struct age_trace_walk_context walk;
    age_status_t status;

    if (!translation)
        return AGE_EINVAL;
    status = age_trace_check_common(trace, snapshot, sizeof(uint64_t));
    if (status != AGE_OK)
        return status;
    if (!trace->profile_loaded)
        return AGE_ESTATE;
    if (!root_physical)
        root_physical = snapshot ? snapshot->kernel_root_pa
                                 : trace->profile.kernel_root_pa;
    walk.trace = trace;
    walk.snapshot = snapshot;
    return age_arm64_pt_translate(
        &(struct age_arm64_pt_config){
            .page_shift = trace->profile.page_shift,
            .levels = trace->profile.levels,
            .va_bits = trace->profile.va_bits,
            .pa_bits = trace->profile.pa_bits,
        },
        age_trace_walk_read, &walk, root_physical,
        virtual_address, translation);
}

static age_status_t age_trace_check_virtual(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t virtual_address,
    size_t size)
{
    age_status_t status = age_trace_check_common(trace, snapshot, size);

    if (status != AGE_OK)
        return status;
    if (size && virtual_address > UINT64_MAX - (size - 1U))
        return AGE_EINVAL;
    return AGE_OK;
}

static age_status_t age_trace_preflight_virtual(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t root_physical,
    uint64_t virtual_address,
    size_t size,
    uint32_t required_access)
{
    while (size) {
        struct age_arm64_translation translation;
        size_t offset;
        size_t chunk;
        age_status_t status = age_trace_translate(
            trace, snapshot, root_physical, virtual_address, &translation);

        if (status != AGE_OK)
            return status;
        if ((translation.access & required_access) != required_access)
            return AGE_EPERM;
        offset = (size_t)(virtual_address & (translation.page_size - 1U));
        chunk = (size_t)translation.page_size - offset;
        if (chunk > size)
            chunk = size;
        virtual_address += chunk;
        size -= chunk;
    }
    return AGE_OK;
}

age_status_t age_trace_read_virtual(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t root_physical,
    uint64_t virtual_address,
    void *buffer,
    size_t size)
{
    uint8_t *destination = buffer;
    age_status_t status;

    if (!buffer && size)
        return AGE_EINVAL;
    status = age_trace_check_virtual(trace, snapshot, virtual_address, size);
    if (status != AGE_OK || !size)
        return status;
    while (size) {
        struct age_arm64_translation translation;
        size_t offset;
        size_t chunk;
        status = age_trace_translate(trace, snapshot, root_physical,
                                       virtual_address, &translation);

        if (status != AGE_OK)
            return status;
        offset = (size_t)(virtual_address & (translation.page_size - 1U));
        chunk = (size_t)translation.page_size - offset;
        if (chunk > size)
            chunk = size;
        status = age_trace_phys_read(trace, snapshot,
                                       translation.physical, destination,
                                       chunk);
        if (status != AGE_OK)
            return status;
        virtual_address += chunk;
        destination += chunk;
        size -= chunk;
    }
    return AGE_OK;
}

age_status_t age_trace_write_virtual(
    const struct age_trace *trace,
    const struct age_trace_snapshot *snapshot,
    uint64_t root_physical,
    uint64_t virtual_address,
    const void *buffer,
    size_t size)
{
    const uint8_t *source = buffer;
    age_status_t status;

    if (!buffer && size)
        return AGE_EINVAL;
    status = age_trace_check_virtual(trace, snapshot, virtual_address, size);
    if (status != AGE_OK || !size)
        return status;
    status = age_trace_preflight_virtual(
        trace, snapshot, root_physical, virtual_address, size,
        AGE_ARM64_ACCESS_WRITE);
    if (status != AGE_OK)
        return status;
    while (size) {
        struct age_arm64_translation translation;
        size_t offset;
        size_t chunk;
        status = age_trace_translate(trace, snapshot, root_physical,
                                       virtual_address, &translation);

        if (status != AGE_OK)
            return status;
        offset = (size_t)(virtual_address & (translation.page_size - 1U));
        chunk = (size_t)translation.page_size - offset;
        if (chunk > size)
            chunk = size;
        status = age_trace_phys_write(trace, snapshot,
                                        translation.physical, source, chunk);
        if (status != AGE_OK)
            return status;
        virtual_address += chunk;
        source += chunk;
        size -= chunk;
    }
    return AGE_OK;
}
