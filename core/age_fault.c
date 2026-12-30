#include "age_internal.h"

static uint32_t age_checksum(const void *buffer, size_t size)
{
    const uint8_t *bytes = buffer;
    uint32_t hash = 2166136261U;

    while (size--) {
        hash ^= *bytes++;
        hash *= 16777619U;
    }
    return hash;
}

static uint32_t age_ledger_checksum(struct age_boot_ledger *ledger)
{
    uint32_t saved = ledger->checksum;
    uint32_t checksum;

    ledger->checksum = 0;
    checksum = age_checksum(ledger, sizeof(*ledger));
    ledger->checksum = saved;
    return checksum;
}

static bool age_ledger_valid(struct age_boot_ledger *ledger)
{
    return ledger->magic == AGE_LEDGER_MAGIC &&
           ledger->version == AGE_LEDGER_VERSION &&
           ledger->struct_size == sizeof(*ledger) &&
           ledger->active_patch_count <= AGE_LEDGER_MAX_ENTRIES &&
           ledger->quarantine_count <= AGE_LEDGER_MAX_ENTRIES &&
           ledger->checksum == age_ledger_checksum(ledger);
}

static void age_ledger_initialize(struct age_core *core)
{
    age_memset(&core->ledger, 0, sizeof(core->ledger));
    core->ledger.magic = AGE_LEDGER_MAGIC;
    core->ledger.version = AGE_LEDGER_VERSION;
    core->ledger.struct_size = sizeof(core->ledger);
    core->ledger.boot_stable = 1;
}

age_status_t age_ledger_save(struct age_core *core)
{
    age_status_t status;

    if (!core)
        return AGE_EINVAL;
    ++core->ledger.generation;
    core->ledger.checksum = 0;
    core->ledger.checksum = age_ledger_checksum(&core->ledger);
    if (!(core->host.capabilities & AGE_HOST_CAP_PERSISTENCE))
        return AGE_OK;
    if (!core->host.persist_write)
        return AGE_ENOTSUP;
    status = core->host.persist_write(core->host.context,
                                      AGE_PERSIST_BOOT_LEDGER,
                                      &core->ledger, sizeof(core->ledger));
    return status;
}

bool age_ledger_quarantined(struct age_core *core,
                              const struct age_identity *identity)
{
    uint32_t index;

    if (!core || !identity)
        return false;
    for (index = 0; index < core->ledger.quarantine_count; ++index) {
        if (age_identity_equal(&core->ledger.quarantine[index], identity))
            return true;
    }
    return false;
}

age_status_t age_ledger_add_quarantine(
    struct age_core *core,
    const struct age_identity *identity)
{
    uint32_t count;

    if (!core || !identity)
        return AGE_EINVAL;
    if (age_ledger_quarantined(core, identity))
        return AGE_OK;
    count = core->ledger.quarantine_count;
    if (count == AGE_LEDGER_MAX_ENTRIES) {
        age_memcpy(&core->ledger.quarantine[0],
                     &core->ledger.quarantine[1],
                     (AGE_LEDGER_MAX_ENTRIES - 1) *
                         sizeof(core->ledger.quarantine[0]));
        count = AGE_LEDGER_MAX_ENTRIES - 1;
    }
    age_memcpy(&core->ledger.quarantine[count], identity,
                 sizeof(core->ledger.quarantine[count]));
    core->ledger.quarantine_count = count + 1;
    return AGE_OK;
}

age_status_t age_ledger_add_active_patch(
    struct age_core *core,
    const struct age_identity *identity)
{
    uint32_t index;

    if (!core || !identity)
        return AGE_EINVAL;
    for (index = 0; index < core->ledger.active_patch_count; ++index) {
        if (age_identity_equal(&core->ledger.active_patches[index], identity))
            return AGE_EEXIST;
    }
    if (core->ledger.active_patch_count == AGE_LEDGER_MAX_ENTRIES)
        return AGE_ENOSPC;
    age_memcpy(&core->ledger.active_patches[
                     core->ledger.active_patch_count++],
                 identity, sizeof(core->ledger.active_patches[0]));
    return AGE_OK;
}

void age_ledger_remove_active_patch(
    struct age_core *core,
    const struct age_identity *identity)
{
    uint32_t index;

    if (!core || !identity)
        return;
    for (index = 0; index < core->ledger.active_patch_count; ++index) {
        if (age_identity_equal(&core->ledger.active_patches[index], identity)) {
            uint32_t remaining = core->ledger.active_patch_count - index - 1;

            if (remaining) {
                age_memcpy(&core->ledger.active_patches[index],
                             &core->ledger.active_patches[index + 1],
                             remaining *
                                 sizeof(core->ledger.active_patches[0]));
            }
            --core->ledger.active_patch_count;
            age_memset(&core->ledger.active_patches[
                             core->ledger.active_patch_count],
                         0, sizeof(core->ledger.active_patches[0]));
            return;
        }
    }
}

age_status_t age_ledger_load(struct age_core *core)
{
    age_status_t status;

    if (!core)
        return AGE_EINVAL;
    age_ledger_initialize(core);
    if (!(core->host.capabilities & AGE_HOST_CAP_PERSISTENCE))
        return AGE_OK;
    if (!core->host.persist_read || !core->host.persist_write)
        return AGE_ENOTSUP;
    status = core->host.persist_read(core->host.context,
                                     AGE_PERSIST_BOOT_LEDGER,
                                     &core->ledger, sizeof(core->ledger));
    if (status == AGE_ENOENT) {
        age_ledger_initialize(core);
        return age_ledger_save(core);
    }
    if (status != AGE_OK)
        return status;
    if (!age_ledger_valid(&core->ledger)) {
        age_log_message(core, AGE_LOG_ERROR,
                          "age boot ledger checksum mismatch");
        return AGE_ECORRUPT;
    }
    if (!core->ledger.boot_stable && core->ledger.last_patch_valid) {
        struct age_identity failed_patch;

        age_memcpy(&failed_patch, &core->ledger.last_patch,
                     sizeof(failed_patch));

        (void)age_ledger_add_quarantine(core, &failed_patch);
        age_ledger_remove_active_patch(core, &failed_patch);
        core->ledger.last_patch_valid = 0;
        core->ledger.boot_stable = 1;
        age_memset(&core->ledger.last_patch, 0,
                     sizeof(core->ledger.last_patch));
        return age_ledger_save(core);
    }
    return AGE_OK;
}

age_status_t age_core_mark_stable(struct age_core *core)
{
    age_status_t status;

    if (!core)
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    core->ledger.boot_stable = 1;
    core->ledger.last_patch_valid = 0;
    age_memset(&core->ledger.last_patch, 0,
                 sizeof(core->ledger.last_patch));
    status = age_ledger_save(core);
    age_unlock(&core->management_lock);
    return status;
}

bool age_core_identity_quarantined(struct age_core *core,
                                     const struct age_identity *identity)
{
    bool quarantined;

    if (!core || !identity)
        return false;
    if (age_lock(core, &core->management_lock) != AGE_OK)
        return true;
    quarantined = age_ledger_quarantined(core, identity);
    age_unlock(&core->management_lock);
    return quarantined;
}

uint32_t age_core_recovery_patch_count(struct age_core *core)
{
    uint32_t count;

    if (!core)
        return 0;
    if (age_lock(core, &core->management_lock) != AGE_OK)
        return 0;
    count = core->ledger.active_patch_count;
    age_unlock(&core->management_lock);
    return count;
}

age_status_t age_core_recovery_patch(
    struct age_core *core,
    uint32_t index,
    struct age_identity *identity_out)
{
    age_status_t status;

    if (!core || !identity_out)
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    if (index >= core->ledger.active_patch_count) {
        age_unlock(&core->management_lock);
        return AGE_ENOENT;
    }
    age_memcpy(identity_out, &core->ledger.active_patches[index],
                 sizeof(*identity_out));
    age_unlock(&core->management_lock);
    return AGE_OK;
}

uint64_t age_core_lock_timeout_count(struct age_core *core)
{
    if (!core)
        return 0;
    return __atomic_load_n(&core->lock_timeouts, __ATOMIC_RELAXED);
}

static struct age_module_slot *age_fault_module(
    struct age_core *core,
    age_module_id_t module_id)
{
    struct age_module_slot *module = age_find_module(core, module_id);

    if (module && module->id != AGE_NUCLEUS_MODULE_ID)
        return module;
    return NULL;
}

static uint32_t age_crash_checksum(struct age_crash_capsule *capsule)
{
    uint32_t saved = capsule->checksum;
    uint32_t checksum;

    capsule->checksum = 0;
    checksum = age_checksum(capsule, sizeof(*capsule));
    capsule->checksum = saved;
    return checksum;
}

void age_core_panic(struct age_core *core,
                      const struct age_fault_report *fault)
{
    struct age_fault_report local_fault;
    struct age_execution_frame *frame;
    struct age_patch_record *patch = NULL;
    struct age_module_slot *module = NULL;
    struct age_crash_capsule capsule;
    age_patch_id_t patch_id;
    age_module_id_t module_id;
    age_status_t lock_status;

    if (!core ||
        __atomic_exchange_n(&core->panic_active, 1, __ATOMIC_ACQ_REL))
        return;
    age_memset(&local_fault, 0, sizeof(local_fault));
    if (fault)
        age_memcpy(&local_fault, fault, sizeof(local_fault));
    age_memset(&capsule, 0, sizeof(capsule));
    capsule.magic = AGE_CRASH_MAGIC;
    capsule.version = 1;
    capsule.struct_size = sizeof(capsule);
    capsule.timestamp_ns = age_now(core);
    age_memcpy(&capsule.fault, &local_fault, sizeof(capsule.fault));
    patch_id = local_fault.suspected_patch;
    module_id = local_fault.suspected_module;
    lock_status = age_lock(core, &core->management_lock);
    if (lock_status == AGE_OK) {
        frame = age_execution_current(core, NULL);
        if (!patch_id && frame)
            patch_id = frame->patch_id;
        if (!module_id && frame)
            module_id = frame->provider_module;
        if (patch_id)
            patch = age_find_patch(core, patch_id);
        if (patch)
            module_id = patch->patch_module;
        module = age_fault_module(core, module_id);
        if (patch) {
            (void)age_ledger_add_quarantine(
                core, &patch->manifest.identity);
            age_ledger_remove_active_patch(core,
                                             &patch->manifest.identity);
        }
        if (module) {
            module->state = AGE_MODULE_QUARANTINED;
            (void)age_ledger_add_quarantine(
                core, &module->descriptor.identity);
        }
        core->ledger.boot_stable = 1;
        core->ledger.last_patch_valid = 0;
        age_memset(&core->ledger.last_patch, 0,
                     sizeof(core->ledger.last_patch));
        (void)age_ledger_save(core);
        if (frame)
            age_memcpy(&capsule.frame, frame, sizeof(capsule.frame));
        if (module)
            age_memcpy(&capsule.module_identity,
                         &module->descriptor.identity,
                         sizeof(capsule.module_identity));
        if (patch)
            age_memcpy(&capsule.patch_identity,
                         &patch->manifest.identity,
                         sizeof(capsule.patch_identity));
        age_unlock(&core->management_lock);
    } else {
        capsule.fault.flags |= AGE_FAULT_FLAG_DEGRADED_CAPTURE;
        age_log_message(core, AGE_LOG_ERROR,
                          "age panic: degraded lock-free capture");
    }
    capsule.fault.suspected_module = module_id;
    capsule.fault.suspected_patch = patch_id;
    capsule.checksum = age_crash_checksum(&capsule);
    if ((core->host.capabilities & AGE_HOST_CAP_PERSISTENCE) &&
        core->host.persist_write) {
        (void)core->host.persist_write(core->host.context,
                                       AGE_PERSIST_CRASH_CAPSULE,
                                       &capsule, sizeof(capsule));
    }
    age_log_message(core, AGE_LOG_ERROR,
                      "age panic: module quarantined, reboot requested");
    if ((core->host.capabilities & AGE_HOST_CAP_REBOOT) &&
        core->host.emergency_reboot)
        core->host.emergency_reboot(core->host.context, local_fault.reason);
}
