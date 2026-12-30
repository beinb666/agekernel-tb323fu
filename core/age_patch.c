#include "age_internal.h"

#define AGE_TRANSACTION_OPEN 1U
#define AGE_TRANSACTION_COMMITTED 2U
#define AGE_TRANSACTION_ABORTED 3U

static bool age_patch_manifest_valid(
    const struct age_patch_manifest *manifest)
{
    return manifest && manifest->struct_size >= sizeof(*manifest) &&
           age_version_major(manifest->abi_version) == AGE_ABI_MAJOR &&
           age_strnlen(manifest->name, AGE_NAME_MAX) < AGE_NAME_MAX;
}

static bool age_patch_identity_active(
    struct age_core *core,
    const struct age_identity *identity)
{
    uint32_t index;

    for (index = 0; index < core->config.max_active_patches; ++index) {
        if (core->patches[index].in_use &&
            age_identity_equal(&core->patches[index].manifest.identity,
                                 identity))
            return true;
    }
    return false;
}

static bool age_patch_identity_persisted(
    struct age_core *core,
    const struct age_identity *identity)
{
    uint32_t index;

    for (index = 0; index < core->ledger.active_patch_count; ++index) {
        if (age_identity_equal(&core->ledger.active_patches[index], identity))
            return true;
    }
    return false;
}

static struct age_patch_record *age_free_patch_record(
    struct age_core *core)
{
    uint32_t index;

    for (index = 0; index < core->config.max_active_patches; ++index) {
        if (!core->patches[index].in_use)
            return &core->patches[index];
    }
    return NULL;
}

age_status_t age_patch_begin(
    struct age_core *core,
    age_module_id_t patch_module,
    const struct age_patch_manifest *manifest,
    struct age_patch_transaction *transaction)
{
    struct age_module_slot *module;
    age_status_t status = AGE_OK;

    if (!core || !transaction || !age_patch_manifest_valid(manifest))
        return AGE_EINVAL;
    if ((core->host.capabilities &
         (AGE_HOST_CAP_PERSISTENCE | AGE_HOST_CAP_REBOOT)) !=
            (AGE_HOST_CAP_PERSISTENCE | AGE_HOST_CAP_REBOOT) ||
        !core->host.persist_write || !core->host.emergency_reboot)
        return AGE_ENOTSUP;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    module = age_find_module(core, patch_module);
    if (!module || module->state != AGE_MODULE_ACTIVE) {
        status = AGE_ENOENT;
    } else if (!(module->descriptor.capabilities & AGE_CAP_PATCH_MODULE)) {
        status = AGE_EPERM;
    } else if (age_ledger_quarantined(core, &manifest->identity)) {
        status = AGE_EQUARANTINED;
    } else if (age_patch_identity_active(core, &manifest->identity)) {
        status = AGE_EEXIST;
    } else if ((manifest->flags & AGE_PATCH_RECOVERY) &&
               !age_patch_identity_persisted(core, &manifest->identity)) {
        status = AGE_ENOENT;
    } else if (!(manifest->flags & AGE_PATCH_RECOVERY) &&
               age_patch_identity_persisted(core, &manifest->identity)) {
        status = AGE_EEXIST;
    } else {
        age_memset(transaction, 0, sizeof(*transaction));
        transaction->core = core;
        age_memcpy(&transaction->manifest, manifest,
                     sizeof(transaction->manifest));
        transaction->patch_module = patch_module;
        transaction->patch_id = core->next_patch_id++;
        transaction->state = AGE_TRANSACTION_OPEN;
    }
    age_unlock(&core->management_lock);
    return status;
}

static bool age_patch_mode_valid(uint32_t mode)
{
    return mode == AGE_PATCH_BEFORE || mode == AGE_PATCH_AFTER ||
           mode == AGE_PATCH_WRAP || mode == AGE_PATCH_REPLACE;
}

age_status_t age_patch_stage(
    struct age_patch_transaction *transaction,
    const struct age_patch_operation *operation)
{
    struct age_core *core;
    struct age_service_slot *service;
    struct age_method_slot *method;
    struct age_module_slot *module;
    struct age_patch_operation staged;
    uint32_t index;
    uint64_t epoch;
    age_status_t status;

    if (!transaction || !operation || !operation->implementation ||
        !age_patch_mode_valid(operation->mode) ||
        !operation->interface_major || !operation->method_id ||
        transaction->state != AGE_TRANSACTION_OPEN || !transaction->core)
        return AGE_EINVAL;
    if (transaction->operation_count >= AGE_PATCH_MAX_OPERATIONS)
        return AGE_ENOSPC;
    for (index = 0; index < transaction->operation_count; ++index) {
        const struct age_patch_operation *existing =
            &transaction->operations[index];

        if (age_uuid_equal(&existing->service_uuid,
                             &operation->service_uuid) &&
            existing->interface_major == operation->interface_major &&
            existing->method_id == operation->method_id)
            return AGE_EEXIST;
    }
    core = transaction->core;
    status = age_dispatch_enter(core, &epoch);
    if (status != AGE_OK)
        return status;
    (void)epoch;
    service = age_find_service(core, &operation->service_uuid,
                                 operation->interface_major, NULL);
    method = age_find_method(service, operation->method_id);
    module = age_find_module(core, transaction->patch_module);
    if (!service || !method) {
        status = AGE_ENOENT;
    } else if (!(service->descriptor.flags & AGE_SERVICE_PATCHABLE)) {
        status = AGE_EPERM;
    } else if ((service->descriptor.flags & AGE_SERVICE_FRAMEWORK) &&
               (!module || !(module->descriptor.capabilities &
                             AGE_CAP_PATCH_FRAMEWORK))) {
        status = AGE_EPERM;
    } else if (method->layer_count >=
               core->config.max_patch_layers_per_method) {
        status = AGE_ENOSPC;
    } else {
        age_memcpy(&staged, operation, sizeof(staged));
        if (!staged.expected_generation)
            staged.expected_generation = method->generation;
        age_memcpy(&transaction->operations[transaction->operation_count++],
                     &staged, sizeof(staged));
        status = AGE_OK;
    }
    age_dispatch_leave(core);
    return status;
}

static age_status_t age_patch_validate_commit(
    struct age_core *core,
    struct age_patch_transaction *transaction)
{
    struct age_module_slot *module =
        age_find_module(core, transaction->patch_module);
    uint32_t index;

    if (!module || module->state != AGE_MODULE_ACTIVE)
        return AGE_ENOENT;
    if (age_ledger_quarantined(core, &transaction->manifest.identity))
        return AGE_EQUARANTINED;
    if (age_patch_identity_active(core, &transaction->manifest.identity))
        return AGE_EEXIST;
    for (index = 0; index < transaction->operation_count; ++index) {
        struct age_patch_operation *operation =
            &transaction->operations[index];
        struct age_service_slot *service = age_find_service(
            core, &operation->service_uuid, operation->interface_major, NULL);
        struct age_method_slot *method =
            age_find_method(service, operation->method_id);

        if (!service || !method)
            return AGE_ENOENT;
        if (!(service->descriptor.flags & AGE_SERVICE_PATCHABLE))
            return AGE_EPERM;
        if ((service->descriptor.flags & AGE_SERVICE_FRAMEWORK) &&
            !(module->descriptor.capabilities & AGE_CAP_PATCH_FRAMEWORK))
            return AGE_EPERM;
        if (method->generation != operation->expected_generation)
            return AGE_ESTALE;
        if (method->layer_count >=
            core->config.max_patch_layers_per_method)
            return AGE_ENOSPC;
    }
    return AGE_OK;
}

static void age_patch_sort_layers(struct age_method_slot *method)
{
    uint32_t index;

    for (index = 1; index < method->layer_count; ++index) {
        struct age_patch_layer layer;
        uint32_t position = index;

        age_memcpy(&layer, &method->layers[index], sizeof(layer));

        while (position > 0) {
            struct age_patch_layer *previous =
                &method->layers[position - 1];
            bool before = layer.priority > previous->priority ||
                          (layer.priority == previous->priority &&
                           layer.patch_id < previous->patch_id);

            if (!before)
                break;
            age_memcpy(&method->layers[position], previous,
                         sizeof(method->layers[position]));
            --position;
        }
        age_memcpy(&method->layers[position], &layer, sizeof(layer));
    }
}

static void age_patch_apply(struct age_core *core,
                              struct age_patch_transaction *transaction,
                              struct age_patch_record *record)
{
    uint32_t index;

    for (index = 0; index < transaction->operation_count; ++index) {
        struct age_patch_operation *operation =
            &transaction->operations[index];
        struct age_service_slot *service = age_find_service(
            core, &operation->service_uuid, operation->interface_major, NULL);
        struct age_method_slot *method =
            age_find_method(service, operation->method_id);
        struct age_patch_layer *layer =
            &method->layers[method->layer_count++];

        layer->patch_id = transaction->patch_id;
        layer->patch_module = transaction->patch_module;
        layer->mode = operation->mode;
        layer->priority = operation->priority;
        layer->implementation = operation->implementation;
        layer->implementation_context = operation->implementation_context;
        age_patch_sort_layers(method);
        ++method->generation;
    }
    age_memset(record, 0, sizeof(*record));
    record->in_use = true;
    record->patch_id = transaction->patch_id;
    record->patch_module = transaction->patch_module;
    age_memcpy(&record->manifest, &transaction->manifest,
                 sizeof(record->manifest));
    record->operation_count = transaction->operation_count;
}

static age_status_t age_patch_restore_persisted_ledger(
    struct age_core *core,
    const struct age_boot_ledger *ledger,
    age_status_t original_status)
{
    age_status_t status;

    age_memcpy(&core->ledger, ledger, sizeof(core->ledger));
    status = age_ledger_save(core);
    if (status != AGE_OK) {
        age_log_message(core, 4U,
                          "patch: persistent ledger rollback failed");
        return status;
    }
    return original_status;
}

age_status_t age_patch_commit(struct age_patch_transaction *transaction)
{
    struct age_core *core;
    struct age_patch_record *record;
    struct age_boot_ledger old_ledger;
    uint64_t epoch;
    age_status_t status;

    if (!transaction || transaction->state != AGE_TRANSACTION_OPEN ||
        !transaction->core || !transaction->operation_count)
        return AGE_EINVAL;
    core = transaction->core;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    status = age_patch_validate_commit(core, transaction);
    if (status != AGE_OK)
        goto out_unlock;
    record = age_free_patch_record(core);
    if (!record) {
        status = AGE_ENOSPC;
        goto out_unlock;
    }
    age_memcpy(&old_ledger, &core->ledger, sizeof(old_ledger));
    if (!(transaction->manifest.flags & AGE_PATCH_RECOVERY)) {
        core->ledger.boot_stable = 0;
        core->ledger.last_patch_valid = 1;
        age_memcpy(&core->ledger.last_patch,
                     &transaction->manifest.identity,
                     sizeof(core->ledger.last_patch));
        status = age_ledger_add_active_patch(
            core, &transaction->manifest.identity);
        if (status != AGE_OK)
            goto restore_ledger;
        status = age_ledger_save(core);
        if (status != AGE_OK)
            goto restore_ledger;
    }
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK)
        goto restore_persisted_ledger;
    age_patch_apply(core, transaction, record);
    age_dispatch_resume(core, epoch);
    transaction->state = AGE_TRANSACTION_COMMITTED;
    status = AGE_OK;
    goto out_unlock;

restore_persisted_ledger:
    if (!(transaction->manifest.flags & AGE_PATCH_RECOVERY))
        status = age_patch_restore_persisted_ledger(
            core, &old_ledger, status);
    goto out_unlock;
restore_ledger:
    age_memcpy(&core->ledger, &old_ledger, sizeof(core->ledger));
out_unlock:
    age_unlock(&core->management_lock);
    return status;
}

void age_patch_abort(struct age_patch_transaction *transaction)
{
    if (!transaction || transaction->state != AGE_TRANSACTION_OPEN)
        return;
    transaction->state = AGE_TRANSACTION_ABORTED;
    transaction->operation_count = 0;
    transaction->core = NULL;
}

static uint32_t age_method_remove_patch(struct age_method_slot *method,
                                          age_patch_id_t patch_id)
{
    uint32_t read_index;
    uint32_t write_index = 0;
    uint32_t removed = 0;

    for (read_index = 0; read_index < method->layer_count; ++read_index) {
        if (method->layers[read_index].patch_id == patch_id) {
            ++removed;
            continue;
        }
        if (write_index != read_index)
            age_memcpy(&method->layers[write_index],
                         &method->layers[read_index],
                         sizeof(method->layers[write_index]));
        ++write_index;
    }
    if (removed) {
        age_memset(&method->layers[write_index], 0,
                     (method->layer_count - write_index) *
                         sizeof(*method->layers));
        method->layer_count = write_index;
        ++method->generation;
    }
    return removed;
}

static uint32_t age_patch_layer_count(struct age_core *core,
                                        age_patch_id_t patch_id)
{
    uint32_t service_index;
    uint32_t count = 0;

    for (service_index = 0; service_index < core->config.max_services;
         ++service_index) {
        struct age_service_slot *service = &core->services[service_index];
        uint32_t method_index;

        if (!service->in_use)
            continue;
        for (method_index = 0; method_index < service->method_count;
             ++method_index) {
            struct age_method_slot *method =
                &service->methods[method_index];
            uint32_t layer_index;

            for (layer_index = 0; layer_index < method->layer_count;
                 ++layer_index) {
                if (method->layers[layer_index].patch_id == patch_id)
                    ++count;
            }
        }
    }
    return count;
}

age_status_t age_patch_remove_module_atomic(
    struct age_core *core,
    age_module_id_t patch_module)
{
    struct age_boot_ledger old_ledger;
    uint32_t patch_count = 0;
    uint32_t patch_index;
    uint64_t epoch;
    age_status_t status;

    if (!core || !patch_module)
        return AGE_EINVAL;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    for (patch_index = 0;
         patch_index < core->config.max_active_patches; ++patch_index) {
        struct age_patch_record *record = &core->patches[patch_index];

        if (!record->in_use || record->patch_module != patch_module)
            continue;
        if (age_patch_layer_count(core, record->patch_id) !=
            record->operation_count) {
            status = AGE_ECORRUPT;
            goto out_unlock;
        }
        ++patch_count;
    }
    if (!patch_count) {
        status = AGE_OK;
        goto out_unlock;
    }
    age_memcpy(&old_ledger, &core->ledger, sizeof(old_ledger));
    for (patch_index = 0;
         patch_index < core->config.max_active_patches; ++patch_index) {
        struct age_patch_record *record = &core->patches[patch_index];

        if (!record->in_use || record->patch_module != patch_module)
            continue;
        age_ledger_remove_active_patch(core, &record->manifest.identity);
        if (core->ledger.last_patch_valid &&
            age_identity_equal(&core->ledger.last_patch,
                                 &record->manifest.identity)) {
            core->ledger.last_patch_valid = 0;
            core->ledger.boot_stable = 1;
            age_memset(&core->ledger.last_patch, 0,
                         sizeof(core->ledger.last_patch));
        }
    }
    status = age_ledger_save(core);
    if (status != AGE_OK) {
        age_memcpy(&core->ledger, &old_ledger, sizeof(core->ledger));
        goto out_unlock;
    }
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK) {
        status = age_patch_restore_persisted_ledger(
            core, &old_ledger, status);
        goto out_unlock;
    }
    for (patch_index = 0;
         patch_index < core->config.max_active_patches; ++patch_index) {
        struct age_patch_record *record = &core->patches[patch_index];
        uint32_t service_index;

        if (!record->in_use || record->patch_module != patch_module)
            continue;
        for (service_index = 0;
             service_index < core->config.max_services; ++service_index) {
            struct age_service_slot *service =
                &core->services[service_index];
            uint32_t method_index;

            if (!service->in_use)
                continue;
            for (method_index = 0; method_index < service->method_count;
                 ++method_index)
                (void)age_method_remove_patch(
                    &service->methods[method_index], record->patch_id);
        }
        age_memset(record, 0, sizeof(*record));
    }
    age_dispatch_resume(core, epoch);
    status = AGE_OK;
out_unlock:
    age_unlock(&core->management_lock);
    return status;
}

age_status_t age_patch_remove(struct age_core *core,
                                  age_patch_id_t patch_id)
{
    struct age_patch_record *record;
    struct age_boot_ledger old_ledger;
    uint32_t service_index;
    uint32_t removed = 0;
    uint64_t epoch;
    age_status_t status;

    if (!core || !patch_id)
        return AGE_EINVAL;
    if (age_execution_active(core))
        return AGE_EBUSY;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    record = age_find_patch(core, patch_id);
    if (!record) {
        status = AGE_ENOENT;
        goto out_unlock;
    }
    age_memcpy(&old_ledger, &core->ledger, sizeof(old_ledger));
    age_ledger_remove_active_patch(core, &record->manifest.identity);
    if (core->ledger.last_patch_valid &&
        age_identity_equal(&core->ledger.last_patch,
                             &record->manifest.identity)) {
        core->ledger.last_patch_valid = 0;
        core->ledger.boot_stable = 1;
        age_memset(&core->ledger.last_patch, 0,
                     sizeof(core->ledger.last_patch));
    }
    status = age_ledger_save(core);
    if (status != AGE_OK) {
        age_memcpy(&core->ledger, &old_ledger, sizeof(core->ledger));
        goto out_unlock;
    }
    status = age_dispatch_quiesce(core, &epoch);
    if (status != AGE_OK) {
        status = age_patch_restore_persisted_ledger(
            core, &old_ledger, status);
        goto out_unlock;
    }
    for (service_index = 0; service_index < core->config.max_services;
         ++service_index) {
        struct age_service_slot *service = &core->services[service_index];
        uint32_t method_index;

        if (!service->in_use)
            continue;
        for (method_index = 0; method_index < service->method_count;
             ++method_index) {
            removed += age_method_remove_patch(&service->methods[method_index],
                                                 patch_id);
        }
    }
    age_memset(record, 0, sizeof(*record));
    age_dispatch_resume(core, epoch);
    status = removed ? AGE_OK : AGE_ECORRUPT;
out_unlock:
    age_unlock(&core->management_lock);
    return status;
}

age_status_t age_patch_remove_owned(struct age_core *core,
                                        age_module_id_t patch_module,
                                        age_patch_id_t patch_id)
{
    struct age_patch_record *record;
    age_status_t status;

    if (!core || !patch_module || !patch_id)
        return AGE_EINVAL;
    status = age_lock(core, &core->management_lock);
    if (status != AGE_OK)
        return status;
    record = age_find_patch(core, patch_id);
    if (!record) {
        age_unlock(&core->management_lock);
        return AGE_ENOENT;
    }
    if (record->patch_module != patch_module) {
        age_unlock(&core->management_lock);
        return AGE_EPERM;
    }
    age_unlock(&core->management_lock);
    return age_patch_remove(core, patch_id);
}
