#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "age/core.h"
#include "age/xox_image.h"
#include "age/xox_link.h"
#include "age/xox_loader.h"

struct simulator {
    unsigned char ledger[8192];
    size_t ledger_size;
    unsigned char crash[2048];
    size_t crash_size;
    uint64_t clock_ns;
    uint32_t reboot_count;
    uint32_t reboot_reason;
    uint32_t xox_events[16];
    uint32_t xox_event_count;
    uint32_t xox_fail_event;
    bool xox_fail_link;
    uint32_t xox_map_count;
    uint32_t xox_link_count;
    uint32_t xox_unmap_count;
    int xox_patch_addition;
    bool xox_publish_service;
    struct age_service_descriptor xox_service_descriptor;
    struct age_method_descriptor xox_service_method;
    bool xox_install_dynamic_patch;
    struct age_uuid xox_patch_service_uuid;
    bool xox_check_module_isolation;
    uint32_t async_notify_count;
    uint32_t api_release_count;
};

struct arithmetic_request {
    int value;
};

struct arithmetic_response {
    int value;
};

struct base_context {
    int bias;
};

struct wrap_context {
    int addition;
    struct age_core *core;
    bool panic;
};

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (!(expression)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,        \
                    __LINE__, #expression);                                   \
            return 1;                                                         \
        }                                                                     \
    } while (0)

static void *sim_alloc(void *context, size_t size, size_t alignment)
{
    (void)context;
    (void)alignment;
    return calloc(1, size);
}

static void sim_free(void *context, void *address, size_t size)
{
    (void)context;
    (void)size;
    free(address);
}

static uint64_t sim_time(void *context)
{
    struct simulator *simulator = context;

    simulator->clock_ns += 100;
    return simulator->clock_ns;
}

static uint32_t sim_execution_slot(void *context)
{
    (void)context;
    return 0;
}

static void sim_relax(void *context)
{
    (void)context;
}

static age_status_t sim_persist_read(void *context, uint32_t record,
                                       void *buffer, size_t size)
{
    struct simulator *simulator = context;
    const void *source;
    size_t source_size;

    if (record == AGE_PERSIST_BOOT_LEDGER) {
        source = simulator->ledger;
        source_size = simulator->ledger_size;
    } else if (record == AGE_PERSIST_CRASH_CAPSULE) {
        source = simulator->crash;
        source_size = simulator->crash_size;
    } else {
        return AGE_ENOENT;
    }
    if (!source_size)
        return AGE_ENOENT;
    if (source_size != size)
        return AGE_ECORRUPT;
    memcpy(buffer, source, size);
    return AGE_OK;
}

static age_status_t sim_persist_write(void *context, uint32_t record,
                                        const void *buffer, size_t size)
{
    struct simulator *simulator = context;
    void *destination;
    size_t capacity;
    size_t *stored_size;

    if (record == AGE_PERSIST_BOOT_LEDGER) {
        destination = simulator->ledger;
        capacity = sizeof(simulator->ledger);
        stored_size = &simulator->ledger_size;
    } else if (record == AGE_PERSIST_CRASH_CAPSULE) {
        destination = simulator->crash;
        capacity = sizeof(simulator->crash);
        stored_size = &simulator->crash_size;
    } else {
        return AGE_EINVAL;
    }
    if (size > capacity)
        return AGE_ENOSPC;
    memcpy(destination, buffer, size);
    *stored_size = size;
    return AGE_OK;
}

static age_status_t sim_verify_xox(
    void *context,
    const void *signed_data,
    size_t signed_size,
    const void *signature,
    size_t signature_size,
    const struct age_identity *module_identity)
{
    const unsigned char *bytes = signature;
    size_t index;

    (void)context;
    if (!signed_data || !signed_size || !signature || !signature_size ||
        !module_identity)
        return AGE_EINVAL;
    for (index = 0; index < signature_size; ++index) {
        if (bytes[index] != 0x5a)
            return AGE_EPERM;
    }
    return AGE_OK;
}

static void sim_reboot(void *context, uint32_t reason)
{
    struct simulator *simulator = context;

    ++simulator->reboot_count;
    simulator->reboot_reason = reason;
}

static void sim_log(void *context, uint32_t level, const char *message)
{
    (void)context;
    (void)level;
    (void)message;
}

static void sim_async_notify(void *context)
{
    struct simulator *simulator = context;

    ++simulator->async_notify_count;
}

static void sim_api_release_owner(void *context, age_module_id_t owner)
{
    struct simulator *simulator = context;

    if (owner)
        ++simulator->api_release_count;
}

static struct age_host_ops simulator_host(struct simulator *simulator)
{
    struct age_host_ops host;

    memset(&host, 0, sizeof(host));
    host.abi_version = AGE_HOST_ABI_VERSION;
    host.struct_size = sizeof(host);
    host.capabilities = AGE_HOST_CAP_PERSISTENCE |
                        AGE_HOST_CAP_REBOOT |
                        AGE_HOST_CAP_EXECUTION_SLOTS |
                        AGE_HOST_CAP_XOX_VERIFY |
                        AGE_HOST_CAP_ASYNC_NOTIFY;
    host.context = simulator;
    host.alloc = sim_alloc;
    host.free = sim_free;
    host.time_ns = sim_time;
    host.execution_slot = sim_execution_slot;
    host.relax = sim_relax;
    host.persist_read = sim_persist_read;
    host.persist_write = sim_persist_write;
    host.verify_xox_image = sim_verify_xox;
    host.emergency_reboot = sim_reboot;
    host.log = sim_log;
    host.async_notify = sim_async_notify;
    host.api_release_owner = sim_api_release_owner;
    return host;
}

static struct age_identity identity(uint8_t seed)
{
    struct age_identity result;
    size_t index;

    memset(&result, 0, sizeof(result));
    for (index = 0; index < sizeof(result.uuid.bytes); ++index)
        result.uuid.bytes[index] = (uint8_t)(seed + index);
    for (index = 0; index < sizeof(result.build_hash); ++index)
        result.build_hash[index] = (uint8_t)(seed ^ index);
    return result;
}

static size_t align_up(size_t value, size_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static uint32_t image_checksum(const unsigned char *bytes, size_t size)
{
    size_t checksum_offset = offsetof(struct age_xox_header, checksum);
    uint32_t hash = 2166136261U;
    size_t index;

    for (index = 0; index < size; ++index) {
        unsigned char value = bytes[index];

        if (index >= checksum_offset &&
            index < checksum_offset + sizeof(uint32_t))
            value = 0;
        hash ^= value;
        hash *= 16777619U;
    }
    return hash;
}

static struct age_module_descriptor module_descriptor(
    uint8_t seed, const char *name, uint64_t capabilities)
{
    struct age_module_descriptor descriptor;

    memset(&descriptor, 0, sizeof(descriptor));
    descriptor.abi_version = AGE_XOX_ABI_VERSION;
    descriptor.struct_size = sizeof(descriptor);
    descriptor.identity = identity(seed);
    snprintf(descriptor.name, sizeof(descriptor.name), "%s", name);
    descriptor.capabilities = capabilities;
    return descriptor;
}

static age_status_t arithmetic_base(struct age_call_context *call,
                                      void *implementation_context,
                                      const void *request,
                                      size_t request_size,
                                      void *response,
                                      size_t *response_size)
{
    const struct arithmetic_request *input = request;
    struct arithmetic_response *output = response;
    const struct base_context *base = implementation_context;

    if (!call || !base || request_size != sizeof(*input) || !response_size ||
        *response_size < sizeof(*output))
        return AGE_EINVAL;
    output->value = input->value + base->bias;
    *response_size = sizeof(*output);
    return AGE_OK;
}

static age_status_t arithmetic_wrap(struct age_call_context *call,
                                      void *patch_context,
                                      age_next_fn next,
                                      void *next_context,
                                      const void *request,
                                      size_t request_size,
                                      void *response,
                                      size_t *response_size)
{
    struct wrap_context *wrap = patch_context;
    struct arithmetic_response *output = response;
    age_status_t status;

    if (!call || !wrap || !call->patch_id)
        return AGE_ESTATE;
    if (wrap->panic) {
        struct age_fault_report fault;

        memset(&fault, 0, sizeof(fault));
        fault.reason = AGE_FAULT_PATCH_FAILURE;
        age_core_panic(wrap->core, &fault);
        return AGE_EPANIC;
    }
    if (!next)
        return AGE_ESTATE;
    status = next(next_context, request, request_size, response, response_size);
    if (status == AGE_OK)
        output->value += wrap->addition;
    return status;
}

static age_status_t arithmetic_replace(struct age_call_context *call,
                                         void *patch_context,
                                         age_next_fn next,
                                         void *next_context,
                                         const void *request,
                                         size_t request_size,
                                         void *response,
                                         size_t *response_size)
{
    struct arithmetic_response *output = response;
    const int *replacement = patch_context;

    (void)next;
    (void)next_context;
    (void)request;
    (void)request_size;
    if (!call || !call->patch_id || !replacement || !response_size ||
        *response_size < sizeof(*output))
        return AGE_EINVAL;
    output->value = *replacement;
    *response_size = sizeof(*output);
    return AGE_OK;
}

static age_status_t loader_arithmetic_wrap(
    struct age_call_context *call,
    void *patch_context,
    age_next_fn next,
    void *next_context,
    const void *request,
    size_t request_size,
    void *response,
    size_t *response_size)
{
    const int *addition = patch_context;
    struct arithmetic_response *output = response;
    age_status_t status;

    if (!call || !call->patch_id || !addition || !next)
        return AGE_EINVAL;
    status = next(next_context, request, request_size, response, response_size);
    if (status == AGE_OK)
        output->value += *addition;
    return status;
}

static age_status_t sim_xox_map(
    void *context,
    const struct age_xox_image_view *image,
    struct age_xox_mapping *mapping_out)
{
    struct simulator *simulator = context;

    if (!simulator || !image || !image->header || !mapping_out)
        return AGE_EINVAL;
    ++simulator->xox_map_count;
    mapping_out->handle = simulator;
    return AGE_OK;
}

static void sim_xox_unmap(void *context, struct age_xox_mapping *mapping)
{
    struct simulator *simulator = context;

    if (!simulator || !mapping)
        return;
    ++simulator->xox_unmap_count;
    mapping->handle = NULL;
}

static age_status_t sim_xox_link(
    void *context,
    struct age_xox_mapping *mapping,
    const struct age_xox_image_view *image,
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id)
{
    struct simulator *simulator = context;

    if (!simulator || !mapping || mapping->handle != simulator || !image ||
        !image->header || !runtime ||
        runtime->abi_version != AGE_XOX_ABI_VERSION || !module_id)
        return AGE_EINVAL;
    ++simulator->xox_link_count;
    if (simulator->xox_fail_link)
        return AGE_ESTATE;
    return AGE_OK;
}

static age_status_t sim_xox_invoke(
    void *context,
    const struct age_xox_mapping *mapping,
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id,
    uint32_t event,
    const void *payload,
    size_t payload_size)
{
    struct simulator *simulator = context;
    age_status_t status;

    (void)payload;
    (void)payload_size;
    if (!simulator || !mapping || mapping->handle != simulator || !runtime ||
        runtime->abi_version != AGE_XOX_ABI_VERSION || !module_id)
        return AGE_EINVAL;
    if (simulator->xox_event_count >=
        sizeof(simulator->xox_events) / sizeof(simulator->xox_events[0]))
        return AGE_ENOSPC;
    simulator->xox_events[simulator->xox_event_count++] = event;
    if (simulator->xox_fail_event == event)
        return AGE_ESTATE;
    if (event == AGE_XOX_PROBE) {
        const struct age_uuid memory_uuid =
            AGE_MEMORY_INTERFACE_UUID_INIT;
        const struct age_uuid scheduler_uuid =
            AGE_SCHEDULER_INTERFACE_UUID_INIT;
        const struct age_uuid process_uuid =
            AGE_PROCESS_INTERFACE_UUID_INIT;
        const struct age_uuid unknown_uuid = {{0xffU}};
        const struct age_memory_ops_v1 *memory_ops;
        const struct age_scheduler_ops_v1 *scheduler_ops;
        const struct age_process_ops_v1 *process_ops;
        const void *interface = NULL;

        if (!runtime->query_interface ||
            runtime->struct_size < AGE_XOX_RUNTIME_V4_11_SIZE)
            return AGE_ESTATE;
        status = runtime->query_interface(
            runtime->context, &memory_uuid,
            AGE_MEMORY_INTERFACE_VERSION, &interface);
        memory_ops = interface;
        if (status != AGE_OK || !memory_ops ||
            memory_ops->abi_version != AGE_MEMORY_INTERFACE_VERSION ||
            memory_ops->struct_size != sizeof(*memory_ops) ||
            !memory_ops->snapshot_begin || !memory_ops->task_read)
            return AGE_ESTATE;
        interface = NULL;
        status = runtime->query_interface(
            runtime->context, &scheduler_uuid,
            AGE_SCHEDULER_INTERFACE_VERSION, &interface);
        scheduler_ops = interface;
        if (status != AGE_OK || !scheduler_ops ||
            scheduler_ops->abi_version !=
                AGE_SCHEDULER_INTERFACE_VERSION ||
            scheduler_ops->struct_size != sizeof(*scheduler_ops) ||
            !scheduler_ops->async_submit_priority)
            return AGE_ESTATE;
        interface = NULL;
        status = runtime->query_interface(
            runtime->context, &process_uuid,
            AGE_PROCESS_INTERFACE_VERSION, &interface);
        process_ops = interface;
        if (status != AGE_OK || !process_ops ||
            process_ops->abi_version != AGE_PROCESS_INTERFACE_VERSION ||
            process_ops->struct_size != sizeof(*process_ops) ||
            !process_ops->thread_create || !process_ops->thread_park ||
            !process_ops->thread_unpark)
            return AGE_ESTATE;
        status = runtime->query_interface(
            runtime->context, &scheduler_uuid, age_version(2, 0),
            &interface);
        if (status != AGE_EVERSION)
            return AGE_ESTATE;
        status = runtime->query_interface(
            runtime->context, &unknown_uuid, age_version(1, 0),
            &interface);
        if (status != AGE_ENOENT)
            return AGE_ESTATE;
    }
    if (event == AGE_XOX_INIT && simulator->xox_check_module_isolation) {
        status = runtime->heartbeat(runtime->context, module_id - 1);
        if (status != AGE_EPERM)
            return AGE_ESTATE;
        status = runtime->service_publish(
            runtime->context, module_id - 1,
            &simulator->xox_service_descriptor,
            &simulator->xox_service_method, 1);
        if (status != AGE_EPERM)
            return AGE_ESTATE;
    }
    if (event == AGE_XOX_INIT && simulator->xox_publish_service) {
        status = runtime->service_publish(
            runtime->context, module_id, &simulator->xox_service_descriptor,
            &simulator->xox_service_method, 1);
        if (status != AGE_OK)
            return status;
    }
    if (event == AGE_XOX_INIT && simulator->xox_install_dynamic_patch) {
        struct age_patch_manifest manifest;
        struct age_patch_transaction transaction;
        struct age_patch_operation operation;

        memset(&manifest, 0, sizeof(manifest));
        manifest.abi_version = AGE_XOX_ABI_VERSION;
        manifest.struct_size = sizeof(manifest);
        manifest.identity = identity(0xde);
        snprintf(manifest.name, sizeof(manifest.name), "loader.dynamic.patch");
        memset(&operation, 0, sizeof(operation));
        operation.service_uuid = simulator->xox_patch_service_uuid;
        operation.interface_major = 1;
        operation.method_id = 1;
        operation.mode = AGE_PATCH_WRAP;
        operation.priority = 5;
        operation.implementation = loader_arithmetic_wrap;
        operation.implementation_context = &simulator->xox_patch_addition;
        status = runtime->patch_begin(runtime->context, module_id, &manifest,
                                      &transaction);
        if (status != AGE_OK)
            return status;
        status = runtime->patch_stage(runtime->context, &transaction,
                                      &operation);
        if (status == AGE_OK)
            status = runtime->patch_commit(runtime->context, &transaction);
        if (status != AGE_OK) {
            age_patch_abort(&transaction);
            return status;
        }
    }
    return AGE_OK;
}

static age_status_t sim_xox_resolve_patch(
    void *context,
    const struct age_xox_mapping *mapping,
    uint64_t function_offset,
    uint64_t context_offset,
    age_patch_fn *implementation_out,
    void **implementation_context_out)
{
    struct simulator *simulator = context;

    if (!simulator || !mapping || mapping->handle != simulator ||
        function_offset != 0 || context_offset != 0 || !implementation_out ||
        !implementation_context_out)
        return AGE_EINVAL;
    *implementation_out = loader_arithmetic_wrap;
    *implementation_context_out = &simulator->xox_patch_addition;
    return AGE_OK;
}

static struct age_xox_executor_ops simulator_executor(
    struct simulator *simulator)
{
    struct age_xox_executor_ops executor;

    memset(&executor, 0, sizeof(executor));
    executor.abi_version = AGE_XOX_EXECUTOR_ABI_VERSION;
    executor.struct_size = sizeof(executor);
    executor.context = simulator;
    executor.map = sim_xox_map;
    executor.link = sim_xox_link;
    executor.unmap = sim_xox_unmap;
    executor.invoke = sim_xox_invoke;
    executor.resolve_patch = sim_xox_resolve_patch;
    return executor;
}

static size_t build_xox_patch_image(
    unsigned char *blob,
    size_t capacity,
    struct age_identity module_identity,
    const struct age_uuid *service_uuid)
{
    struct age_xox_header *header = (struct age_xox_header *)blob;
    struct age_xox_manifest *manifest;
    struct age_xox_patch_record *patch;
    size_t cursor;

    if (!blob || capacity < 1024 || !service_uuid)
        return 0;
    memset(blob, 0, capacity);
    cursor = align_up(sizeof(*header), 16);
    header->magic = AGE_XOX_MAGIC;
    header->header_size = sizeof(*header);
    header->format_version = AGE_XOX_FORMAT_VERSION;
    header->required_abi_version = AGE_XOX_ABI_VERSION;
    header->architecture = AGE_XOX_ARCH_AARCH64;
    header->flags = AGE_XOX_IMAGE_PATCH;
    header->text_offset = cursor;
    header->text_size = 16;
    cursor += header->text_size;
    cursor = align_up(cursor, 8);
    header->data_offset = cursor;
    header->data_size = 8;
    header->bss_size = 8;
    cursor += header->data_size;
    cursor = align_up(cursor, 8);
    header->manifest_offset = cursor;
    header->manifest_size = sizeof(*manifest);
    manifest = (struct age_xox_manifest *)(blob + cursor);
    manifest->identity = module_identity;
    snprintf(manifest->name, sizeof(manifest->name), "loader.patch");
    manifest->capabilities = AGE_CAP_PATCH_MODULE |
                             AGE_CAP_PATCH_FRAMEWORK;
    manifest->watchdog_timeout_ns = 1000000000ULL;
    cursor += sizeof(*manifest);
    cursor = align_up(cursor, 8);
    header->patch_table_offset = cursor;
    header->patch_count = 1;
    patch = (struct age_xox_patch_record *)(blob + cursor);
    patch->service_uuid = *service_uuid;
    patch->interface_major = 1;
    patch->method_id = 1;
    patch->mode = AGE_PATCH_WRAP;
    patch->priority = 10;
    cursor += sizeof(*patch);
    cursor = align_up(cursor, 8);
    header->signature_offset = cursor;
    header->signature_size = 64;
    memset(blob + cursor, 0x5a, header->signature_size);
    cursor += header->signature_size;
    header->image_size = cursor;
    header->checksum = image_checksum(blob, header->signature_offset);
    return cursor;
}

static age_status_t call_arithmetic(struct age_core *core,
                                      const struct age_service_ref *service,
                                      int input,
                                      int *output)
{
    struct arithmetic_request request = {input};
    struct arithmetic_response response;
    size_t response_size = sizeof(response);
    age_status_t status;

    status = age_service_call(core, service, 1, &request, sizeof(request),
                                &response, &response_size);
    if (status == AGE_OK)
        *output = response.value;
    return status;
}

static int test_service_update_and_framework_patch(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    struct age_module_descriptor consumer_descriptor;
    struct age_module_descriptor patch_descriptor;
    age_module_id_t consumer;
    age_module_id_t patch_module;
    struct age_uuid service_uuid = {{0x41, 0x47, 0x45, 0x00, 0x00, 4}};
    struct age_service_descriptor service_descriptor;
    struct age_method_descriptor method;
    struct age_service_ref service;
    struct base_context base_v1 = {1};
    struct base_context base_v2 = {10};
    struct wrap_context wrap = {100, NULL, false};
    struct age_patch_manifest manifest;
    struct age_patch_transaction transaction;
    struct age_patch_operation operation;
    int replacement = 777;
    int output;
    age_patch_id_t wrap_patch;

    memset(&simulator, 0, sizeof(simulator));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    CHECK(age_core_create(&host, &config, &core) == AGE_OK);

    consumer_descriptor = module_descriptor(0x20, "consumer", 0);
    patch_descriptor = module_descriptor(
        0x30, "framework.patch",
        AGE_CAP_PATCH_MODULE | AGE_CAP_PATCH_FRAMEWORK);
    CHECK(age_module_register(core, &consumer_descriptor, &consumer) ==
          AGE_OK);
    CHECK(age_module_register(core, &patch_descriptor, &patch_module) ==
          AGE_OK);

    memset(&service_descriptor, 0, sizeof(service_descriptor));
    service_descriptor.uuid = service_uuid;
    service_descriptor.interface_version = age_version(1, 0);
    service_descriptor.name = "test.service";
    service_descriptor.description = "Test service used by the core harness";
    service_descriptor.flags = AGE_SERVICE_PATCHABLE |
                               AGE_SERVICE_FRAMEWORK;
    memset(&method, 0, sizeof(method));
    method.method_id = 1;
    method.implementation = arithmetic_base;
    method.implementation_context = &base_v1;
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    CHECK(age_service_acquire(core, consumer, &service_uuid,
                                age_version(1, 0), &service) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 5, &output) == AGE_OK);
    CHECK(output == 6);

    service_descriptor.interface_version = age_version(1, 1);
    method.implementation_context = &base_v2;
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 5, &output) == AGE_OK);
    CHECK(output == 15);

    memset(&manifest, 0, sizeof(manifest));
    manifest.abi_version = AGE_XOX_ABI_VERSION;
    manifest.struct_size = sizeof(manifest);
    manifest.identity = identity(0x40);
    snprintf(manifest.name, sizeof(manifest.name), "wrap.patch");
    CHECK(age_patch_begin(core, patch_module, &manifest, &transaction) ==
          AGE_OK);
    memset(&operation, 0, sizeof(operation));
    operation.service_uuid = service_uuid;
    operation.interface_major = 1;
    operation.method_id = 1;
    operation.mode = AGE_PATCH_WRAP;
    operation.priority = 100;
    operation.implementation = arithmetic_wrap;
    operation.implementation_context = &wrap;
    CHECK(age_patch_stage(&transaction, &operation) == AGE_OK);
    wrap_patch = transaction.patch_id;
    CHECK(age_patch_commit(&transaction) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 5, &output) == AGE_OK);
    CHECK(output == 115);

    manifest.identity = identity(0x41);
    snprintf(manifest.name, sizeof(manifest.name), "replace.patch");
    CHECK(age_patch_begin(core, patch_module, &manifest, &transaction) ==
          AGE_OK);
    operation.mode = AGE_PATCH_REPLACE;
    operation.priority = 200;
    operation.implementation = arithmetic_replace;
    operation.implementation_context = &replacement;
    operation.expected_generation = 0;
    CHECK(age_patch_stage(&transaction, &operation) == AGE_OK);
    CHECK(age_patch_commit(&transaction) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 5, &output) == AGE_OK);
    CHECK(output == 877);
    CHECK(age_patch_remove(core, transaction.patch_id) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 5, &output) == AGE_OK);
    CHECK(output == 115);
    CHECK(age_patch_remove(core, wrap_patch) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 5, &output) == AGE_OK);
    CHECK(output == 15);

    manifest.identity = identity(0x42);
    snprintf(manifest.name, sizeof(manifest.name), "faulted.hook");
    CHECK(age_patch_begin(core, patch_module, &manifest, &transaction) ==
          AGE_OK);
    operation.mode = AGE_PATCH_WRAP;
    operation.implementation = arithmetic_wrap;
    operation.implementation_context = &wrap;
    operation.expected_generation = 0;
    CHECK(age_patch_stage(&transaction, &operation) == AGE_OK);
    CHECK(age_patch_commit(&transaction) == AGE_OK);
    CHECK(age_module_quarantine(core, patch_module, NULL) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 5, &output) == AGE_OK);
    CHECK(output == 15);

    age_core_destroy(core);
    return 0;
}

static int test_stale_transaction(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    struct age_module_descriptor provider_descriptor;
    struct age_module_descriptor patch_descriptor;
    age_module_id_t provider;
    age_module_id_t patch_module;
    struct age_service_descriptor service_descriptor;
    struct age_method_descriptor method;
    struct age_patch_manifest manifest;
    struct age_patch_transaction transaction;
    struct age_patch_operation operation;
    struct age_service_ref service;
    struct base_context base_v1 = {1};
    struct base_context base_v2 = {2};
    struct wrap_context wrap = {1, NULL, false};
    int output;

    memset(&simulator, 0, sizeof(simulator));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    provider_descriptor = module_descriptor(
        0x50, "provider", AGE_CAP_PUBLISH_SERVICE);
    patch_descriptor = module_descriptor(
        0x51, "patch", AGE_CAP_PATCH_MODULE);
    CHECK(age_module_register(core, &provider_descriptor, &provider) ==
          AGE_OK);
    CHECK(age_module_register(core, &patch_descriptor, &patch_module) ==
          AGE_OK);
    memset(&service_descriptor, 0, sizeof(service_descriptor));
    service_descriptor.uuid = identity(0x52).uuid;
    service_descriptor.interface_version = age_version(1, 0);
    service_descriptor.name = "test.service";
    service_descriptor.description = "Test service used by the core harness";
    service_descriptor.flags = AGE_SERVICE_PATCHABLE;
    memset(&method, 0, sizeof(method));
    method.method_id = 1;
    method.implementation = arithmetic_base;
    method.implementation_context = &base_v1;
    CHECK(age_service_publish(core, provider, &service_descriptor, &method,
                                1) == AGE_OK);
    CHECK(age_service_acquire(core, provider, &service_descriptor.uuid,
                                age_version(1, 0), &service) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 1, &output) == AGE_OK);
    CHECK(output == 2);
    memset(&manifest, 0, sizeof(manifest));
    manifest.abi_version = AGE_XOX_ABI_VERSION;
    manifest.struct_size = sizeof(manifest);
    manifest.identity = identity(0x53);
    snprintf(manifest.name, sizeof(manifest.name), "stale.patch");
    CHECK(age_patch_begin(core, patch_module, &manifest, &transaction) ==
          AGE_OK);
    memset(&operation, 0, sizeof(operation));
    operation.service_uuid = service_descriptor.uuid;
    operation.interface_major = 1;
    operation.method_id = 1;
    operation.mode = AGE_PATCH_WRAP;
    operation.implementation = arithmetic_wrap;
    operation.implementation_context = &wrap;
    CHECK(age_patch_stage(&transaction, &operation) == AGE_OK);
    method.implementation_context = &base_v2;
    CHECK(age_service_publish(core, provider, &service_descriptor, &method,
                                1) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 1, &output) == AGE_OK);
    CHECK(output == 3);
    CHECK(age_patch_commit(&transaction) == AGE_ESTALE);
    age_patch_abort(&transaction);
    age_core_destroy(core);
    return 0;
}

static int test_panic_quarantine_and_recovery(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    struct age_module_descriptor consumer_descriptor;
    struct age_module_descriptor patch_descriptor;
    age_module_id_t consumer;
    age_module_id_t patch_module;
    struct age_service_descriptor service_descriptor;
    struct age_method_descriptor method;
    struct age_service_ref service;
    struct age_patch_manifest manifest;
    struct age_patch_transaction transaction;
    struct age_patch_operation operation;
    struct base_context base = {1};
    struct wrap_context wrap;
    int output;

    memset(&simulator, 0, sizeof(simulator));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    consumer_descriptor = module_descriptor(0x60, "consumer", 0);
    patch_descriptor = module_descriptor(
        0x61, "panic.patch.module",
        AGE_CAP_PATCH_MODULE | AGE_CAP_PATCH_FRAMEWORK);
    CHECK(age_module_register(core, &consumer_descriptor, &consumer) ==
          AGE_OK);
    CHECK(age_module_register(core, &patch_descriptor, &patch_module) ==
          AGE_OK);
    memset(&service_descriptor, 0, sizeof(service_descriptor));
    service_descriptor.uuid = identity(0x62).uuid;
    service_descriptor.interface_version = age_version(1, 0);
    service_descriptor.name = "test.service";
    service_descriptor.description = "Test service used by the core harness";
    service_descriptor.flags = AGE_SERVICE_PATCHABLE |
                               AGE_SERVICE_FRAMEWORK;
    memset(&method, 0, sizeof(method));
    method.method_id = 1;
    method.implementation = arithmetic_base;
    method.implementation_context = &base;
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    CHECK(age_service_acquire(core, consumer, &service_descriptor.uuid,
                                age_version(1, 0), &service) == AGE_OK);
    memset(&manifest, 0, sizeof(manifest));
    manifest.abi_version = AGE_XOX_ABI_VERSION;
    manifest.struct_size = sizeof(manifest);
    manifest.identity = identity(0x63);
    snprintf(manifest.name, sizeof(manifest.name), "panic.patch");
    CHECK(age_patch_begin(core, patch_module, &manifest, &transaction) ==
          AGE_OK);
    memset(&operation, 0, sizeof(operation));
    operation.service_uuid = service_descriptor.uuid;
    operation.interface_major = 1;
    operation.method_id = 1;
    operation.mode = AGE_PATCH_WRAP;
    operation.priority = 10;
    operation.implementation = arithmetic_wrap;
    memset(&wrap, 0, sizeof(wrap));
    wrap.core = NULL;
    wrap.panic = false;
    operation.implementation_context = &wrap;
    CHECK(age_patch_stage(&transaction, &operation) == AGE_OK);
    CHECK(age_patch_commit(&transaction) == AGE_OK);
    CHECK(age_module_quarantine(core, patch_module, NULL) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 1, &output) == AGE_OK);
    CHECK(output == 2);
    CHECK(simulator.reboot_count == 0);
    CHECK(simulator.reboot_reason == 0);
    CHECK(simulator.crash_size == 0);
    CHECK(age_core_identity_quarantined(core,
                                          &patch_descriptor.identity));
    age_core_destroy(core);

    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    CHECK(age_module_register(core, &patch_descriptor, &patch_module) ==
          AGE_EQUARANTINED);
    CHECK(age_core_recovery_patch_count(core) == 0);
    age_core_destroy(core);
    return 0;
}

static int test_unstable_patch_rolls_back_on_boot(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    struct age_module_descriptor patch_descriptor;
    age_module_id_t patch_module;
    struct age_service_descriptor service_descriptor;
    struct age_method_descriptor method;
    struct age_patch_manifest manifest;
    struct age_patch_transaction transaction;
    struct age_patch_operation operation;
    struct base_context base = {1};
    struct wrap_context wrap = {1, NULL, false};

    memset(&simulator, 0, sizeof(simulator));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    patch_descriptor = module_descriptor(
        0x70, "probation.patch.module",
        AGE_CAP_PATCH_MODULE | AGE_CAP_PATCH_FRAMEWORK);
    CHECK(age_module_register(core, &patch_descriptor, &patch_module) ==
          AGE_OK);
    memset(&service_descriptor, 0, sizeof(service_descriptor));
    service_descriptor.uuid = identity(0x71).uuid;
    service_descriptor.interface_version = age_version(1, 0);
    service_descriptor.name = "test.service";
    service_descriptor.description = "Test service used by the core harness";
    service_descriptor.flags = AGE_SERVICE_PATCHABLE |
                               AGE_SERVICE_FRAMEWORK;
    memset(&method, 0, sizeof(method));
    method.method_id = 1;
    method.implementation = arithmetic_base;
    method.implementation_context = &base;
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    memset(&manifest, 0, sizeof(manifest));
    manifest.abi_version = AGE_XOX_ABI_VERSION;
    manifest.struct_size = sizeof(manifest);
    manifest.identity = identity(0x72);
    snprintf(manifest.name, sizeof(manifest.name), "probation.patch");
    CHECK(age_patch_begin(core, patch_module, &manifest, &transaction) ==
          AGE_OK);
    memset(&operation, 0, sizeof(operation));
    operation.service_uuid = service_descriptor.uuid;
    operation.interface_major = 1;
    operation.method_id = 1;
    operation.mode = AGE_PATCH_WRAP;
    operation.implementation = arithmetic_wrap;
    operation.implementation_context = &wrap;
    CHECK(age_patch_stage(&transaction, &operation) == AGE_OK);
    CHECK(age_patch_commit(&transaction) == AGE_OK);
    CHECK(age_core_recovery_patch_count(core) == 1);
    age_core_destroy(core);

    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    CHECK(age_core_recovery_patch_count(core) == 0);
    CHECK(age_core_identity_quarantined(core, &manifest.identity));
    age_core_destroy(core);
    return 0;
}

static int test_stable_patch_reloads_from_recovery_plan(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    struct age_module_descriptor consumer_descriptor;
    struct age_module_descriptor patch_descriptor;
    age_module_id_t consumer;
    age_module_id_t patch_module;
    struct age_service_descriptor service_descriptor;
    struct age_method_descriptor method;
    struct age_service_ref service;
    struct age_patch_manifest manifest;
    struct age_patch_transaction transaction;
    struct age_patch_operation operation;
    struct age_identity recovered;
    struct base_context base = {1};
    struct wrap_context wrap = {5, NULL, false};
    int output;

    memset(&simulator, 0, sizeof(simulator));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    consumer_descriptor = module_descriptor(0x80, "consumer", 0);
    patch_descriptor = module_descriptor(
        0x81, "recovery.patch.module",
        AGE_CAP_PATCH_MODULE | AGE_CAP_PATCH_FRAMEWORK);
    memset(&service_descriptor, 0, sizeof(service_descriptor));
    service_descriptor.uuid = identity(0x82).uuid;
    service_descriptor.interface_version = age_version(1, 0);
    service_descriptor.name = "test.service";
    service_descriptor.description = "Test service used by the core harness";
    service_descriptor.flags = AGE_SERVICE_PATCHABLE |
                               AGE_SERVICE_FRAMEWORK;
    memset(&method, 0, sizeof(method));
    method.method_id = 1;
    method.implementation = arithmetic_base;
    method.implementation_context = &base;
    memset(&manifest, 0, sizeof(manifest));
    manifest.abi_version = AGE_XOX_ABI_VERSION;
    manifest.struct_size = sizeof(manifest);
    manifest.identity = identity(0x83);
    snprintf(manifest.name, sizeof(manifest.name), "recovery.patch");
    memset(&operation, 0, sizeof(operation));
    operation.service_uuid = service_descriptor.uuid;
    operation.interface_major = 1;
    operation.method_id = 1;
    operation.mode = AGE_PATCH_WRAP;
    operation.implementation = arithmetic_wrap;
    operation.implementation_context = &wrap;

    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    CHECK(age_module_register(core, &consumer_descriptor, &consumer) ==
          AGE_OK);
    CHECK(age_module_register(core, &patch_descriptor, &patch_module) ==
          AGE_OK);
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    CHECK(age_patch_begin(core, patch_module, &manifest, &transaction) ==
          AGE_OK);
    CHECK(age_patch_stage(&transaction, &operation) == AGE_OK);
    CHECK(age_patch_commit(&transaction) == AGE_OK);
    CHECK(age_core_mark_stable(core) == AGE_OK);
    age_core_destroy(core);

    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    CHECK(age_core_recovery_patch_count(core) == 1);
    CHECK(age_core_recovery_patch(core, 0, &recovered) == AGE_OK);
    CHECK(memcmp(&recovered, &manifest.identity, sizeof(recovered)) == 0);
    CHECK(age_module_register(core, &consumer_descriptor, &consumer) ==
          AGE_OK);
    CHECK(age_module_register(core, &patch_descriptor, &patch_module) ==
          AGE_OK);
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    CHECK(age_service_acquire(core, consumer, &service_descriptor.uuid,
                                age_version(1, 0), &service) == AGE_OK);
    manifest.flags = AGE_PATCH_RECOVERY;
    CHECK(age_patch_begin(core, patch_module, &manifest, &transaction) ==
          AGE_OK);
    CHECK(age_patch_stage(&transaction, &operation) == AGE_OK);
    CHECK(age_patch_commit(&transaction) == AGE_OK);
    CHECK(call_arithmetic(core, &service, 1, &output) == AGE_OK);
    CHECK(output == 7);
    CHECK(age_patch_remove_owned(core, consumer, transaction.patch_id) ==
          AGE_EPERM);
    CHECK(age_patch_remove_owned(core, patch_module,
                                   transaction.patch_id) == AGE_OK);
    CHECK(age_core_recovery_patch_count(core) == 0);
    age_core_destroy(core);
    return 0;
}

static int test_watchdog_quarantines_module(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    struct age_module_descriptor descriptor;
    age_module_id_t module_id;

    memset(&simulator, 0, sizeof(simulator));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    descriptor = module_descriptor(0x90, "watchdog.module", 0);
    CHECK(age_module_register(core, &descriptor, &module_id) == AGE_OK);
    CHECK(age_module_watchdog_configure(core, module_id, 50) == AGE_OK);
    CHECK(age_core_watchdog_poll(core) == AGE_OK);
    CHECK(simulator.reboot_count == 0);
    CHECK(simulator.reboot_reason == 0);
    {
        uint32_t state = AGE_MODULE_EMPTY;

        CHECK(age_module_get_state(core, module_id, &state) == AGE_OK);
        CHECK(state == AGE_MODULE_QUARANTINED);
    }
    CHECK(age_core_identity_quarantined(core, &descriptor.identity));
    age_core_destroy(core);
    return 0;
}

static int test_xox4_loader_lifecycle(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config core_config;
    struct age_core *core;
    struct age_xox_loader_config loader_config;
    struct age_xox_loader *loader;
    struct age_module_descriptor consumer_descriptor;
    age_module_id_t consumer;
    age_module_id_t module_id;
    struct age_service_descriptor service_descriptor;
    struct age_method_descriptor method;
    struct age_service_ref service;
    struct age_service_ref provided_service;
    struct base_context base = {1};
    struct base_context provided_base = {3};
    unsigned char blob[1024];
    size_t blob_size;
    struct age_xox_header *header;
    struct age_xox_manifest *manifest;
    uint32_t state;
    int output;

    memset(&simulator, 0, sizeof(simulator));
    simulator.xox_patch_addition = 7;
    host = simulator_host(&simulator);
    age_core_default_config(&core_config);
    CHECK(age_core_create(&host, &core_config, &core) == AGE_OK);
    consumer_descriptor = module_descriptor(0xb0, "loader.consumer", 0);
    CHECK(age_module_register(core, &consumer_descriptor, &consumer) ==
          AGE_OK);
    memset(&service_descriptor, 0, sizeof(service_descriptor));
    service_descriptor.uuid = identity(0xb1).uuid;
    service_descriptor.interface_version = age_version(1, 0);
    service_descriptor.name = "test.service";
    service_descriptor.description = "Test service used by the core harness";
    service_descriptor.flags = AGE_SERVICE_PATCHABLE |
                               AGE_SERVICE_FRAMEWORK;
    memset(&method, 0, sizeof(method));
    method.method_id = 1;
    method.implementation = arithmetic_base;
    method.implementation_context = &base;
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    CHECK(age_service_acquire(core, consumer, &service_descriptor.uuid,
                                age_version(1, 0), &service) == AGE_OK);
    simulator.xox_publish_service = true;
    simulator.xox_service_descriptor.uuid = identity(0xb3).uuid;
    simulator.xox_service_descriptor.interface_version = age_version(1, 0);
    simulator.xox_service_descriptor.name = "loader.test";
    simulator.xox_service_descriptor.description =
        "Loader lifecycle test service";
    simulator.xox_service_method.method_id = 1;
    simulator.xox_service_method.implementation = arithmetic_base;
    simulator.xox_service_method.implementation_context = &provided_base;
    simulator.xox_install_dynamic_patch = true;
    simulator.xox_patch_service_uuid = service_descriptor.uuid;
    simulator.xox_check_module_isolation = true;
    blob_size = build_xox_patch_image(blob, sizeof(blob), identity(0xb2),
                                      &service_descriptor.uuid);
    CHECK(blob_size != 0);
    header = (struct age_xox_header *)blob;
    manifest = (struct age_xox_manifest *)(blob + header->manifest_offset);
    header->flags |= AGE_XOX_IMAGE_SERVICE_PROVIDER;
    manifest->capabilities |= AGE_CAP_PUBLISH_SERVICE;
    header->checksum = image_checksum(blob, header->signature_offset);
    age_xox_loader_default_config(&loader_config);
    loader_config.max_modules = 4;
    loader_config.executor = simulator_executor(&simulator);
    CHECK(age_xox_loader_create(core, &loader_config, &loader) == AGE_OK);
    CHECK(age_xox_loader_load(loader, blob, blob_size, &module_id) ==
          AGE_OK);
    CHECK(module_id != 0);
    CHECK(age_xox_loader_module_count(loader) == 1);
    CHECK(simulator.xox_map_count == 1);
    CHECK(simulator.xox_link_count == 1);
    CHECK(simulator.xox_unmap_count == 0);
    CHECK(simulator.xox_event_count == 3);
    CHECK(simulator.xox_events[0] == AGE_XOX_PROBE);
    CHECK(simulator.xox_events[1] == AGE_XOX_INIT);
    CHECK(simulator.xox_events[2] == AGE_XOX_START);
    CHECK(age_module_get_state(core, module_id, &state) == AGE_OK);
    CHECK(state == AGE_MODULE_ACTIVE);
    CHECK(call_arithmetic(core, &service, 10, &output) == AGE_OK);
    CHECK(output == 25);
    CHECK(age_service_acquire(core, consumer,
                                &simulator.xox_service_descriptor.uuid,
                                age_version(1, 0), &provided_service) ==
          AGE_OK);
    CHECK(call_arithmetic(core, &provided_service, 10, &output) == AGE_OK);
    CHECK(output == 13);
    CHECK(age_xox_loader_unload(loader, module_id) == AGE_OK);
    CHECK(age_xox_loader_module_count(loader) == 0);
    CHECK(simulator.xox_unmap_count == 1);
    CHECK(simulator.api_release_count == 1);
    CHECK(simulator.xox_event_count == 6);
    CHECK(simulator.xox_events[3] == AGE_XOX_QUIESCE);
    CHECK(simulator.xox_events[4] == AGE_XOX_STOP);
    CHECK(simulator.xox_events[5] == AGE_XOX_FINI);
    CHECK(age_module_get_state(core, module_id, &state) == AGE_ENOENT);
    CHECK(call_arithmetic(core, &service, 10, &output) == AGE_OK);
    CHECK(output == 11);
    CHECK(call_arithmetic(core, &provided_service, 10, &output) ==
          AGE_ESTALE);
    CHECK(age_xox_loader_destroy(loader) == AGE_OK);
    age_core_destroy(core);
    return 0;
}

static int test_xox4_loader_start_failure_rolls_back(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config core_config;
    struct age_core *core;
    struct age_xox_loader_config loader_config;
    struct age_xox_loader *loader;
    struct age_service_descriptor service_descriptor;
    struct age_method_descriptor method;
    struct base_context base = {2};
    unsigned char blob[1024];
    size_t blob_size;
    age_module_id_t module_id = 99;

    memset(&simulator, 0, sizeof(simulator));
    simulator.xox_patch_addition = 5;
    simulator.xox_fail_event = AGE_XOX_START;
    host = simulator_host(&simulator);
    age_core_default_config(&core_config);
    CHECK(age_core_create(&host, &core_config, &core) == AGE_OK);
    memset(&service_descriptor, 0, sizeof(service_descriptor));
    service_descriptor.uuid = identity(0xc0).uuid;
    service_descriptor.interface_version = age_version(1, 0);
    service_descriptor.name = "test.service";
    service_descriptor.description = "Test service used by the core harness";
    service_descriptor.flags = AGE_SERVICE_PATCHABLE |
                               AGE_SERVICE_FRAMEWORK;
    memset(&method, 0, sizeof(method));
    method.method_id = 1;
    method.implementation = arithmetic_base;
    method.implementation_context = &base;
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    blob_size = build_xox_patch_image(blob, sizeof(blob), identity(0xc1),
                                      &service_descriptor.uuid);
    CHECK(blob_size != 0);
    age_xox_loader_default_config(&loader_config);
    loader_config.max_modules = 2;
    loader_config.executor = simulator_executor(&simulator);
    CHECK(age_xox_loader_create(core, &loader_config, &loader) == AGE_OK);
    CHECK(age_xox_loader_load(loader, blob, blob_size, &module_id) ==
          AGE_ESTATE);
    CHECK(module_id == 0);
    CHECK(age_xox_loader_module_count(loader) == 0);
    CHECK(simulator.xox_map_count == 1);
    CHECK(simulator.xox_link_count == 1);
    CHECK(simulator.xox_unmap_count == 1);
    CHECK(simulator.xox_event_count == 4);
    CHECK(simulator.xox_events[0] == AGE_XOX_PROBE);
    CHECK(simulator.xox_events[1] == AGE_XOX_INIT);
    CHECK(simulator.xox_events[2] == AGE_XOX_START);
    CHECK(simulator.xox_events[3] == AGE_XOX_FINI);
    simulator.xox_fail_event = 0;
    simulator.xox_fail_link = true;
    simulator.xox_event_count = 0;
    module_id = 99;
    CHECK(age_xox_loader_load(loader, blob, blob_size, &module_id) ==
          AGE_ESTATE);
    CHECK(module_id == 0);
    CHECK(age_xox_loader_module_count(loader) == 0);
    CHECK(simulator.xox_map_count == 2);
    CHECK(simulator.xox_link_count == 2);
    CHECK(simulator.xox_unmap_count == 2);
    CHECK(simulator.xox_event_count == 0);
    CHECK(age_xox_loader_destroy(loader) == AGE_OK);
    age_core_destroy(core);
    return 0;
}

static int test_xox4_image_validation(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    unsigned char blob[1024];
    struct age_xox_header *header = (struct age_xox_header *)blob;
    struct age_xox_manifest *manifest;
    struct age_xox_patch_record *patch;
    struct age_xox_import_record *import;
    struct age_xox_relocation_record *relocation;
    struct age_xox_image_view view;
    size_t cursor;

    memset(blob, 0, sizeof(blob));
    cursor = align_up(sizeof(*header), 16);
    header->magic = AGE_XOX_MAGIC;
    header->header_size = sizeof(*header);
    header->format_version = AGE_XOX_FORMAT_VERSION;
    header->required_abi_version = AGE_XOX_ABI_VERSION;
    header->architecture = AGE_XOX_ARCH_AARCH64;
    header->flags = AGE_XOX_IMAGE_PATCH;
    header->text_offset = cursor;
    header->text_size = 16;
    header->entry_offset = 0;
    cursor += header->text_size;
    cursor = align_up(cursor, 8);
    header->data_offset = cursor;
    header->data_size = 8;
    header->bss_size = 8;
    cursor += header->data_size;
    cursor = align_up(cursor, 8);
    header->manifest_offset = cursor;
    header->manifest_size = sizeof(*manifest);
    manifest = (struct age_xox_manifest *)(blob + cursor);
    manifest->identity = identity(0xa0);
    snprintf(manifest->name, sizeof(manifest->name), "xox4.patch");
    manifest->capabilities = AGE_CAP_PATCH_MODULE |
                             AGE_CAP_PATCH_FRAMEWORK;
    manifest->watchdog_timeout_ns = 1000000000ULL;
    cursor += sizeof(*manifest);
    cursor = align_up(cursor, 8);
    header->patch_table_offset = cursor;
    header->patch_count = 1;
    patch = (struct age_xox_patch_record *)(blob + cursor);
    patch->service_uuid = identity(0xa1).uuid;
    patch->interface_major = 1;
    patch->method_id = 1;
    patch->mode = AGE_PATCH_WRAP;
    patch->priority = 10;
    patch->function_offset = 0;
    patch->context_offset = 8;
    cursor += sizeof(*patch);
    cursor = align_up(cursor, 8);
    header->import_table_offset = cursor;
    header->import_count = 1;
    import = (struct age_xox_import_record *)(blob + cursor);
    import->service_uuid = identity(0xa2).uuid;
    import->minimum_version = age_version(1, 0);
    cursor += sizeof(*import);
    cursor = align_up(cursor, 8);
    header->relocation_table_offset = cursor;
    header->relocation_count = 1;
    relocation = (struct age_xox_relocation_record *)(blob + cursor);
    relocation->target_section = AGE_XOX_SECTION_DATA;
    relocation->type = AGE_XOX_RELOC_ABS64;
    relocation->symbol_kind = AGE_XOX_SYMBOL_IMPORT;
    cursor += sizeof(*relocation);
    cursor = align_up(cursor, 8);
    header->signature_offset = cursor;
    header->signature_size = 64;
    memset(blob + cursor, 0x5a, header->signature_size);
    cursor += header->signature_size;
    header->image_size = cursor;
    header->checksum = image_checksum(blob, header->signature_offset);

    CHECK(age_xox_image_parse(blob, cursor, &view) == AGE_OK);
    CHECK(view.header == header);
    CHECK(view.manifest == manifest);
    CHECK(view.patches == patch);
    CHECK(view.imports == import);
    CHECK(view.relocations == relocation);
    CHECK(view.text == blob + header->text_offset);
    memset(&simulator, 0, sizeof(simulator));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    CHECK(age_xox_image_authenticate(core, blob, cursor, &view) == AGE_OK);

    patch->function_offset = header->text_size;
    header->checksum = image_checksum(blob, header->signature_offset);
    CHECK(age_xox_image_parse(blob, cursor, &view) == AGE_ECORRUPT);
    patch->function_offset = 0;
    relocation->symbol_index = 1;
    header->checksum = image_checksum(blob, header->signature_offset);
    CHECK(age_xox_image_parse(blob, cursor, &view) == AGE_ECORRUPT);
    relocation->symbol_index = 0;
    header->signature_offset = header->manifest_offset;
    header->checksum = image_checksum(blob, header->signature_offset);
    CHECK(age_xox_image_parse(blob, cursor, &view) == AGE_ECORRUPT);
    header->signature_offset = cursor - header->signature_size;
    blob[header->signature_offset] = 0x00;
    header->checksum = image_checksum(blob, header->signature_offset);
    CHECK(age_xox_image_authenticate(core, blob, cursor, &view) ==
          AGE_EPERM);
    age_core_destroy(core);
    return 0;
}

struct link_test_symbols {
    uintptr_t imported;
    uintptr_t runtime;
};

static age_status_t link_test_resolve(void *context,
                                        uint32_t symbol_kind,
                                        uint32_t symbol_index,
                                        uintptr_t *value_out)
{
    const struct link_test_symbols *symbols = context;

    if (!symbols || !value_out || symbol_index)
        return AGE_EINVAL;
    if (symbol_kind == AGE_XOX_SYMBOL_IMPORT)
        *value_out = symbols->imported;
    else if (symbol_kind == AGE_XOX_SYMBOL_RUNTIME)
        *value_out = symbols->runtime;
    else
        return AGE_ECORRUPT;
    return AGE_OK;
}

static uint32_t read_le32(const unsigned char *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint64_t read_le64(const unsigned char *bytes)
{
    uint64_t value = 0;
    uint32_t index;

    for (index = 0; index < 8; ++index)
        value |= (uint64_t)bytes[index] << (index * 8U);
    return value;
}

static int test_xox4_relocations(void)
{
    struct age_xox_header header;
    struct age_xox_image_view image;
    struct age_xox_link_layout layout;
    struct age_xox_relocation_record relocations[8];
    struct link_test_symbols symbols;
    uint32_t text[8];
    uint64_t rodata[2];
    uint64_t data[3];
    uint32_t instruction;
    uintptr_t import_page;

    memset(&header, 0, sizeof(header));
    memset(&image, 0, sizeof(image));
    memset(&layout, 0, sizeof(layout));
    memset(relocations, 0, sizeof(relocations));
    memset(text, 0, sizeof(text));
    memset(rodata, 0, sizeof(rodata));
    memset(data, 0, sizeof(data));
    header.text_size = sizeof(text);
    header.rodata_size = sizeof(rodata);
    header.data_size = sizeof(data);
    header.relocation_count =
        sizeof(relocations) / sizeof(relocations[0]);
    image.header = &header;
    image.relocations = relocations;
    layout.text = text;
    layout.rodata = rodata;
    layout.data = data;
    import_page = ((uintptr_t)text & ~(uintptr_t)0xfffU) + 0x3000U;
    symbols.imported = import_page + 0x458U;
    symbols.runtime = (uintptr_t)rodata + 8U;

    relocations[0].target_section = AGE_XOX_SECTION_DATA;
    relocations[0].type = AGE_XOX_RELOC_ABS64;
    relocations[0].addend = 16;
    relocations[0].symbol_kind = AGE_XOX_SYMBOL_IMPORT;
    relocations[1].target_section = AGE_XOX_SECTION_DATA;
    relocations[1].type = AGE_XOX_RELOC_PREL32;
    relocations[1].offset = 8;
    relocations[1].addend = 16;
    relocations[1].symbol_kind = AGE_XOX_SYMBOL_SECTION;
    relocations[1].symbol_index = AGE_XOX_SECTION_DATA;
    relocations[2].target_section = AGE_XOX_SECTION_TEXT;
    relocations[2].type = AGE_XOX_RELOC_CALL26;
    relocations[2].addend = 16;
    relocations[2].symbol_kind = AGE_XOX_SYMBOL_SECTION;
    relocations[2].symbol_index = AGE_XOX_SECTION_TEXT;
    relocations[3].target_section = AGE_XOX_SECTION_TEXT;
    relocations[3].type = AGE_XOX_RELOC_JUMP26;
    relocations[3].offset = 4;
    relocations[3].symbol_kind = AGE_XOX_SYMBOL_SECTION;
    relocations[3].symbol_index = AGE_XOX_SECTION_TEXT;
    relocations[4].target_section = AGE_XOX_SECTION_TEXT;
    relocations[4].type = AGE_XOX_RELOC_ADR_PREL_PG_HI21;
    relocations[4].offset = 8;
    relocations[4].symbol_kind = AGE_XOX_SYMBOL_IMPORT;
    relocations[5].target_section = AGE_XOX_SECTION_TEXT;
    relocations[5].type = AGE_XOX_RELOC_ADD_ABS_LO12_NC;
    relocations[5].offset = 12;
    relocations[5].symbol_kind = AGE_XOX_SYMBOL_IMPORT;
    relocations[6].target_section = AGE_XOX_SECTION_DATA;
    relocations[6].type = AGE_XOX_RELOC_ABS64;
    relocations[6].offset = 16;
    relocations[6].symbol_kind = AGE_XOX_SYMBOL_RUNTIME;
    relocations[7].target_section = AGE_XOX_SECTION_TEXT;
    relocations[7].type = AGE_XOX_RELOC_LDST64_ABS_LO12_NC;
    relocations[7].offset = 16;
    relocations[7].symbol_kind = AGE_XOX_SYMBOL_IMPORT;
    text[0] = 0x94000000U;
    text[1] = 0x14000000U;
    text[2] = 0x90000000U;
    text[3] = 0x91000000U;
    text[4] = 0xf9400000U;

    CHECK(age_xox_apply_relocations(&image, &layout, link_test_resolve,
                                      &symbols) == AGE_OK);
    CHECK(read_le64((const unsigned char *)data) == symbols.imported + 16U);
    CHECK(read_le32((const unsigned char *)data + 8) == 8U);
    CHECK(read_le32((const unsigned char *)text) == 0x94000004U);
    CHECK(read_le32((const unsigned char *)text + 4) == 0x17ffffffU);
    instruction = read_le32((const unsigned char *)text + 8);
    CHECK(((instruction >> 29) & 3U) == 3U);
    CHECK(((instruction >> 5) & 0x7ffffU) == 0U);
    instruction = read_le32((const unsigned char *)text + 12);
    CHECK(((instruction >> 10) & 0xfffU) == 0x458U);
    instruction = read_le32((const unsigned char *)text + 16);
    CHECK(((instruction >> 10) & 0xfffU) == (0x458U >> 3));
    CHECK(read_le64((const unsigned char *)data + 16) == symbols.runtime);

    text[0] = 0x14000000U;
    CHECK(age_xox_apply_relocations(&image, &layout, link_test_resolve,
                                      &symbols) == AGE_ECORRUPT);
    return 0;
}

static int test_async_service_bridge(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    struct age_module_descriptor consumer_descriptor;
    age_module_id_t consumer;
    struct age_uuid service_uuid = {{0x41, 0x53, 0x59, 0x4e, 0x43, 4}};
    struct age_service_descriptor service_descriptor;
    struct age_method_descriptor method;
    struct age_service_ref service;
    struct age_async_claim claim;
    age_async_ticket_t ticket;
    age_async_ticket_t high_ticket;
    uint32_t request = 0x12345678U;
    uint32_t response = 0xaabbccddU;
    uint32_t output = 0;
    size_t output_size;
    age_status_t call_status = AGE_ESTATE;

    memset(&simulator, 0, sizeof(simulator));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    config.max_async_requests = 2;
    config.max_async_request_size = 16;
    config.max_async_response_size = 16;
    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    consumer_descriptor = module_descriptor(0xc0, "async.consumer", 0);
    CHECK(age_module_register(core, &consumer_descriptor, &consumer) ==
          AGE_OK);

    memset(&service_descriptor, 0, sizeof(service_descriptor));
    service_descriptor.uuid = service_uuid;
    service_descriptor.interface_version = age_version(1, 0);
    service_descriptor.name = "test.service";
    service_descriptor.description = "Test service used by the core harness";
    service_descriptor.flags = AGE_SERVICE_ASYNC;
    memset(&method, 0, sizeof(method));
    method.method_id = 7;
    CHECK(age_service_publish(core, AGE_NUCLEUS_MODULE_ID,
                                &service_descriptor, &method, 1) == AGE_OK);
    CHECK(age_service_acquire(core, consumer, &service_uuid,
                                age_version(1, 0), &service) == AGE_OK);
    output_size = sizeof(output);
    CHECK(age_service_call(core, &service, 7, &request, sizeof(request),
                             &output, &output_size) == AGE_ENOTSUP);
    CHECK(age_async_submit(core, &service, 7, &request, sizeof(request),
                             sizeof(response), &ticket) == AGE_OK);
    CHECK(age_async_configure_workers(core, 2U) == AGE_OK);
    CHECK(age_async_submit_priority(core, &service, 7, 7U, &request,
                                      sizeof(request), sizeof(response),
                                      &high_ticket) == AGE_OK);
    CHECK(simulator.async_notify_count == 2);
    CHECK(age_async_claim_next(core, &claim) == AGE_OK);
    CHECK(claim.ticket == high_ticket && claim.priority == 7U &&
          claim.worker_id == 0U && claim.method_id == 7);
    CHECK(claim.request_size == sizeof(request));
    CHECK(memcmp(claim.request, &request, sizeof(request)) == 0);
    CHECK(age_async_claim_next_for_worker(core, 1U, &claim) == AGE_OK);
    CHECK(claim.ticket == ticket && claim.priority == 0U &&
          claim.worker_id == 1U);
    CHECK(age_async_configure_workers(core, 1U) == AGE_EBUSY);
    output_size = sizeof(output);
    CHECK(age_async_take(core, consumer, ticket, &output, &output_size,
                           &call_status) == AGE_EPENDING);
    CHECK(age_async_cancel_module(core, consumer) == AGE_EBUSY);
    CHECK(age_async_complete(core, ticket, AGE_OK, &response,
                               sizeof(response)) == AGE_OK);
    CHECK(age_async_complete(core, high_ticket, AGE_OK, &response,
                               sizeof(response)) == AGE_OK);
    output_size = 1;
    CHECK(age_async_take(core, consumer, ticket, &output, &output_size,
                           &call_status) == AGE_ENOSPC);
    CHECK(output_size == sizeof(response));
    output_size = sizeof(output);
    CHECK(age_async_take(core, consumer, ticket, &output, &output_size,
                           &call_status) == AGE_OK);
    CHECK(output == response && call_status == AGE_OK);
    output_size = sizeof(output);
    CHECK(age_async_take(core, consumer, high_ticket, &output, &output_size,
                           &call_status) == AGE_OK);
    CHECK(age_async_configure_workers(core, 1U) == AGE_OK);
    CHECK(age_service_unpublish(core, AGE_NUCLEUS_MODULE_ID,
                                  &service_uuid, 1) == AGE_OK);
    CHECK(age_module_unregister(core, consumer) == AGE_OK);
    age_core_destroy(core);
    return 0;
}

enum process_test_action {
    PROCESS_TEST_EXIT = 1,
    PROCESS_TEST_SLEEP,
    PROCESS_TEST_PARK,
    PROCESS_TEST_UNPARK,
    PROCESS_TEST_PARK_AND_UNPARK,
};

struct process_test_context {
    struct age_core *core;
    age_module_id_t owner;
    uint64_t wait_key;
    int *trace;
    uint32_t *trace_count;
    int tag;
    uint32_t action;
};

static age_status_t process_test_entry(age_thread_id_t thread,
                                         uintptr_t user_context,
                                         uint64_t run_count)
{
    struct process_test_context *context =
        (struct process_test_context *)user_context;
    age_status_t status;

    if (!context || !context->core || !context->trace ||
        !context->trace_count || !run_count)
        return AGE_EINVAL;
    context->trace[(*context->trace_count)++] = context->tag;
    if (context->action == PROCESS_TEST_SLEEP && run_count == 1U)
        return age_thread_sleep(context->core, context->owner, thread,
                                  1000U);
    if (context->action == PROCESS_TEST_PARK && run_count == 1U)
        return age_thread_park(context->core, context->owner, thread,
                                 context->wait_key);
    if (context->action == PROCESS_TEST_UNPARK) {
        uint32_t woken = 0;

        status = age_thread_unpark(context->core, context->owner,
                                     context->wait_key, 1U, &woken);
        if (status != AGE_OK || woken != 1U)
            return AGE_ESTATE;
    }
    if (context->action == PROCESS_TEST_PARK_AND_UNPARK &&
        run_count == 1U) {
        uint32_t woken = 0;

        status = age_thread_park(context->core, context->owner, thread,
                                   context->wait_key);
        if (status != AGE_EPENDING)
            return status;
        if (age_thread_unpark(context->core, context->owner,
                                context->wait_key, 1U, &woken) != AGE_OK ||
            woken != 1U)
            return AGE_ESTATE;
        return status;
    }
    return age_thread_exit(context->core, context->owner, thread,
                             AGE_OK);
}

static int test_process_thread_scheduler(void)
{
    struct simulator simulator;
    struct age_host_ops host;
    struct age_core_config config;
    struct age_core *core;
    struct age_module_descriptor owner_descriptor;
    struct age_module_descriptor other_descriptor;
    age_module_id_t owner;
    age_module_id_t other;
    age_process_id_t process;
    age_process_id_t process_again;
    age_process_id_t other_process;
    age_thread_id_t low_thread;
    age_thread_id_t high_thread;
    age_thread_id_t first_thread;
    age_thread_id_t second_thread;
    age_thread_id_t sleep_thread;
    age_thread_id_t park_thread;
    age_thread_id_t unpark_thread;
    age_thread_id_t race_thread;
    age_thread_id_t replacement_thread;
    struct age_process_info process_info;
    struct age_thread_info thread_info;
    struct process_test_context contexts[10];
    int trace[32];
    uint32_t trace_count = 0;
    uint64_t wake_deadline;
    uint32_t index;

    memset(&simulator, 0, sizeof(simulator));
    memset(contexts, 0, sizeof(contexts));
    memset(trace, 0, sizeof(trace));
    host = simulator_host(&simulator);
    age_core_default_config(&config);
    config.max_threads = 10;
    CHECK(age_core_create(&host, &config, &core) == AGE_OK);
    owner_descriptor = module_descriptor(0xd0, "process.owner", 0);
    other_descriptor = module_descriptor(0xd1, "process.other", 0);
    CHECK(age_module_register(core, &owner_descriptor, &owner) ==
          AGE_OK);
    CHECK(age_module_register(core, &other_descriptor, &other) ==
          AGE_OK);
    CHECK(age_process_self(core, owner, &process) == AGE_OK);
    CHECK(age_process_self(core, owner, &process_again) == AGE_OK);
    CHECK(process == process_again);
    CHECK(age_process_self(core, other, &other_process) == AGE_OK);
    CHECK(other_process != process);
    CHECK(age_process_get_info(core, owner, process, &process_info) ==
          AGE_OK);
    CHECK(process_info.owner_module == owner &&
          process_info.state == AGE_PROCESS_ACTIVE &&
          process_info.thread_count == 0);

    for (index = 0; index < 10U; ++index) {
        contexts[index].core = core;
        contexts[index].owner = owner;
        contexts[index].trace = trace;
        contexts[index].trace_count = &trace_count;
        contexts[index].action = PROCESS_TEST_EXIT;
    }
    contexts[0].tag = 1;
    contexts[1].tag = 2;
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[0], 1U,
                              &low_thread) == AGE_OK);
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[1], 7U,
                              &high_thread) == AGE_OK);
    CHECK(age_thread_dispatch(core, 0) == AGE_OK);
    CHECK(age_thread_dispatch(core, 0) == AGE_OK);
    CHECK(trace_count == 2 && trace[0] == 2 && trace[1] == 1);

    contexts[2].tag = 3;
    contexts[3].tag = 4;
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[2], 3U,
                              &first_thread) == AGE_OK);
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[3], 3U,
                              &second_thread) == AGE_OK);
    CHECK(age_thread_dispatch(core, 0) == AGE_OK);
    CHECK(age_thread_dispatch(core, 0) == AGE_OK);
    CHECK(trace[2] == 3 && trace[3] == 4);

    contexts[4].tag = 5;
    contexts[4].action = PROCESS_TEST_SLEEP;
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[4], 4U,
                              &sleep_thread) == AGE_OK);
    CHECK(age_thread_dispatch(core, 0) == AGE_EPENDING);
    CHECK(age_thread_get_info(core, owner, sleep_thread, &thread_info) ==
          AGE_OK);
    CHECK(thread_info.state == AGE_THREAD_SLEEPING &&
          thread_info.run_count == 1U);
    wake_deadline = thread_info.wake_deadline_ns;
    CHECK(wake_deadline != 0);
    CHECK(age_thread_dispatch(core, wake_deadline - 1U) == AGE_ENOENT);
    CHECK(age_thread_dispatch(core, wake_deadline) == AGE_OK);
    CHECK(trace[4] == 5 && trace[5] == 5);

    contexts[5].wait_key = 0x1122334455667788ULL;
    contexts[5].tag = 6;
    contexts[5].action = PROCESS_TEST_PARK;
    contexts[6].tag = 7;
    contexts[6].action = PROCESS_TEST_UNPARK;
    contexts[6].wait_key = contexts[5].wait_key;
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[5], 6U,
                              &park_thread) == AGE_OK);
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[6], 2U,
                              &unpark_thread) == AGE_OK);
    CHECK(age_thread_dispatch(core, 0) == AGE_EPENDING);
    CHECK(age_thread_get_info(core, owner, park_thread, &thread_info) ==
          AGE_OK);
    CHECK(thread_info.state == AGE_THREAD_BLOCKED &&
          thread_info.wait_key == contexts[5].wait_key);
    {
        uint32_t woken = 1U;

        CHECK(age_thread_unpark(core, other, contexts[5].wait_key, 1U,
                                  &woken) == AGE_OK);
        CHECK(woken == 0U);
    }
    CHECK(age_thread_dispatch(core, 0) == AGE_OK);
    CHECK(age_thread_dispatch(core, 0) == AGE_OK);
    CHECK(trace[6] == 6 && trace[7] == 7 && trace[8] == 6);

    contexts[7].wait_key = 0xaabbccddU;
    contexts[7].tag = 8;
    contexts[7].action = PROCESS_TEST_PARK_AND_UNPARK;
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[7], 5U,
                              &race_thread) == AGE_OK);
    CHECK(age_thread_dispatch(core, 0) == AGE_EPENDING);
    CHECK(age_thread_get_info(core, owner, race_thread, &thread_info) ==
          AGE_OK);
    CHECK(thread_info.state == AGE_THREAD_RUNNABLE &&
          thread_info.wait_key == 0);
    CHECK(age_thread_dispatch(core, 0) == AGE_OK);

    CHECK(age_thread_get_info(core, owner, high_thread, &thread_info) ==
          AGE_OK);
    CHECK(thread_info.state == AGE_THREAD_STOPPED);
    CHECK(age_process_handle_close(core, owner, high_thread) == AGE_OK);
    contexts[9].tag = 10;
    CHECK(age_thread_create(core, owner,
                              (uintptr_t)process_test_entry,
                              (uintptr_t)&contexts[9], 7U,
                              &replacement_thread) == AGE_OK);
    CHECK(replacement_thread != high_thread);
    CHECK(age_thread_get_info(core, other, replacement_thread,
                                &thread_info) == AGE_ENOENT);
    CHECK(age_thread_get_info(core, owner, high_thread, &thread_info) ==
          AGE_ENOENT);
    CHECK(age_thread_dispatch(core, 0) == AGE_OK);

    CHECK(age_module_unregister(core, owner) == AGE_EBUSY);
    CHECK(age_process_release_owner(core, owner) == AGE_OK);
    CHECK(age_process_get_info(core, owner, process, &process_info) ==
          AGE_OK);
    CHECK(process_info.thread_count == 0);
    CHECK(age_module_unregister(core, owner) == AGE_OK);
    CHECK(age_process_get_info(core, owner, process, &process_info) ==
          AGE_ENOENT);
    CHECK(age_module_unregister(core, other) == AGE_OK);
    age_core_destroy(core);
    return 0;
}

int main(void)
{
    CHECK(test_service_update_and_framework_patch() == 0);
    CHECK(test_stale_transaction() == 0);
    CHECK(test_panic_quarantine_and_recovery() == 0);
    CHECK(test_unstable_patch_rolls_back_on_boot() == 0);
    CHECK(test_stable_patch_reloads_from_recovery_plan() == 0);
    CHECK(test_watchdog_quarantines_module() == 0);
    CHECK(test_xox4_loader_lifecycle() == 0);
    CHECK(test_xox4_loader_start_failure_rolls_back() == 0);
    CHECK(test_xox4_image_validation() == 0);
    CHECK(test_xox4_relocations() == 0);
    CHECK(test_async_service_bridge() == 0);
    CHECK(test_process_thread_scheduler() == 0);
    puts("age core harness: OK");
    return 0;
}
