#include "age/xox_format.h"

static uint64_t hook_call_count;

static void hook_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size--)
        *bytes++ = 0;
}

static const struct age_uuid target_service_uuid = {
    {0xb7, 0xc9, 0xc3, 0xa0, 0x51, 0xa2, 0x44, 0xd9,
     0x9a, 0x2e, 0x0a, 0x2f, 0x6d, 0x4c, 0x9d, 0x32},
};

static age_status_t hook_service_count(
    struct age_call_context *call,
    void *implementation_context,
    const void *request,
    size_t request_size,
    void *response,
    size_t *response_size)
{
    uint64_t *count = implementation_context;

    (void)call;
    (void)request;
    if (request_size || !count || !response || !response_size ||
        *response_size < sizeof(*count))
        return AGE_EINVAL;
    *(uint64_t *)response = *count;
    *response_size = sizeof(*count);
    return AGE_OK;
}

static age_status_t hook_service_patch(
    struct age_call_context *call,
    void *implementation_context,
    age_next_fn next,
    void *next_context,
    const void *request,
    size_t request_size,
    void *response,
    size_t *response_size)
{
    uint64_t *count = implementation_context;
    age_status_t status;

    if (!call || !call->patch_id || !count || !next)
        return AGE_EINVAL;
    (void)__atomic_fetch_add(count, 1U, __ATOMIC_RELAXED);
    status = next(next_context, request, request_size, response, response_size);
    return status;
}

static age_status_t hook_service_install(
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id)
{
    struct age_patch_manifest manifest;
    struct age_patch_transaction transaction;
    struct age_patch_operation operation;
    static const uint8_t build_hash[32] = {
        0x41, 0x47, 0x45, 0x2d, 0x48, 0x4f, 0x4f, 0x4b,
        0x2d, 0x53, 0x45, 0x52, 0x56, 0x49, 0x43, 0x45,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    };
    static const uint8_t patch_uuid[16] = {
        0x71, 0x0e, 0x65, 0x13, 0x28, 0x6a, 0x4f, 0x6d,
        0xa9, 0x12, 0x1a, 0x9c, 0x23, 0xf4, 0xb0, 0x01,
    };
    uint32_t index;
    age_status_t status;

    if (!runtime->patch_begin || !runtime->patch_stage ||
        !runtime->patch_commit)
        return AGE_ENOTSUP;
    hook_zero(&manifest, sizeof(manifest));
    hook_zero(&transaction, sizeof(transaction));
    hook_zero(&operation, sizeof(operation));
    manifest.flags = 0;
    manifest.reserved = 0;
    manifest.identity.uuid.bytes[0] = 0;
    manifest.identity.build_hash[0] = 0;
    manifest.name[0] = '\0';
    manifest.abi_version = AGE_XOX_ABI_VERSION;
    manifest.struct_size = sizeof(manifest);
    for (index = 0; index < sizeof(patch_uuid); ++index)
        manifest.identity.uuid.bytes[index] = patch_uuid[index];
    for (index = 0; index < sizeof(build_hash); ++index)
        manifest.identity.build_hash[index] = build_hash[index];
    manifest.name[0] = 'a';
    manifest.name[1] = 'g';
    manifest.name[2] = 'e';
    manifest.name[3] = '.';
    manifest.name[4] = 'h';
    manifest.name[5] = 'o';
    manifest.name[6] = 'o';
    manifest.name[7] = 'k';
    manifest.name[8] = '\0';

    operation.reserved = 0;
    operation.expected_generation = 0;
    operation.service_uuid = target_service_uuid;
    operation.interface_major = 1;
    operation.method_id = 1;
    operation.mode = AGE_PATCH_WRAP;
    operation.priority = 100;
    operation.implementation = hook_service_patch;
    operation.implementation_context = &hook_call_count;

    status = runtime->patch_begin(runtime->context, module_id, &manifest,
                                  &transaction);
    if (status != AGE_OK)
        return status;
    status = runtime->patch_stage(runtime->context, &transaction, &operation);
    if (status == AGE_OK)
        status = runtime->patch_commit(runtime->context, &transaction);
    return status;
}

static age_status_t hook_service_publish(
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id)
{
    static const uint8_t uuid[16] = {
        0x71, 0x0e, 0x65, 0x13, 0x28, 0x6a, 0x4f, 0x6d,
        0xa9, 0x12, 0x1a, 0x9c, 0x23, 0xf4, 0xb0, 0x02,
    };
    struct age_service_descriptor descriptor;
    struct age_method_descriptor method;
    uint32_t index;

    if (!runtime->service_publish)
        return AGE_ENOTSUP;
    hook_zero(&descriptor, sizeof(descriptor));
    hook_zero(&method, sizeof(method));
    descriptor.flags = 0;
    descriptor.required_capabilities = 0;
    descriptor.name = NULL;
    descriptor.description = NULL;
    method.flags = 0;
    method.implementation_context = NULL;
    for (index = 0; index < sizeof(uuid); ++index)
        descriptor.uuid.bytes[index] = uuid[index];
    descriptor.interface_version = age_version(1, 0);
    descriptor.name = "age.hook.stats";
    descriptor.description =
        "Returns the number of calls observed by this module's demo service hook";
    method.method_id = 1;
    method.implementation = hook_service_count;
    method.implementation_context = &hook_call_count;
    return runtime->service_publish(runtime->context, module_id, &descriptor,
                                    &method, 1);
}

__attribute__((section(".text.entry")))
age_status_t age_xox_entry(
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id,
    uint32_t event,
    const void *payload,
    size_t payload_size)
{
    (void)payload;
    (void)payload_size;
    if (!runtime || runtime->abi_version != AGE_XOX_ABI_VERSION || !module_id)
        return AGE_EINVAL;
    if (event == AGE_XOX_START) {
        age_status_t status = hook_service_publish(runtime, module_id);

        if (status == AGE_OK)
            status = hook_service_install(runtime, module_id);
        if (status == AGE_OK && runtime->heartbeat)
            status = runtime->heartbeat(runtime->context, module_id);
        return status;
    }
    if (event == AGE_XOX_START || event == AGE_XOX_TICK)
        return runtime->heartbeat
            ? runtime->heartbeat(runtime->context, module_id)
            : AGE_ENOTSUP;
    return AGE_OK;
}
