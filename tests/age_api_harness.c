#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "age/api.h"

#define MEMORY_SIZE (1024U * 1024U)
#define PAGE_OFFSET 0xffff000000000000ULL
#define DESC_VALID (1ULL << 0)
#define DESC_TABLE (1ULL << 1)
#define OWNER 7U

struct memory {
    unsigned char bytes[MEMORY_SIZE];
    uint64_t epoch;
};

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (!(expression)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,        \
                    __LINE__, #expression);                                   \
            return 1;                                                         \
        }                                                                     \
    } while (0)

static uint64_t kva(uint64_t physical)
{
    return PAGE_OFFSET + physical;
}

static uint64_t *at(struct memory *memory, uint64_t physical)
{
    return (uint64_t *)&memory->bytes[physical];
}

static age_status_t read_memory(void *context, uint64_t physical,
                                  void *buffer, size_t size)
{
    struct memory *memory = context;

    if (physical > MEMORY_SIZE || size > MEMORY_SIZE - physical)
        return AGE_ECORRUPT;
    memcpy(buffer, &memory->bytes[physical], size);
    return AGE_OK;
}

static age_status_t write_memory(void *context, uint64_t physical,
                                   const void *buffer, size_t size)
{
    struct memory *memory = context;

    if (physical > MEMORY_SIZE || size > MEMORY_SIZE - physical)
        return AGE_ECORRUPT;
    memcpy(&memory->bytes[physical], buffer, size);
    return AGE_OK;
}

static uint64_t live_epoch(void *context)
{
    return ((struct memory *)context)->epoch;
}

static void *model_alloc(void *context, size_t size, size_t alignment)
{
    (void)context;
    (void)alignment;
    return calloc(1U, size);
}

static void model_free(void *context, void *address, size_t size)
{
    (void)context;
    (void)size;
    free(address);
}

static void install_page(struct memory *memory, uint64_t root,
                         uint64_t tables, uint64_t virtual_address,
                         uint64_t physical)
{
    uint32_t l0 = (uint32_t)((virtual_address >> 39) & 0x1ffU);
    uint32_t l1 = (uint32_t)((virtual_address >> 30) & 0x1ffU);
    uint32_t l2 = (uint32_t)((virtual_address >> 21) & 0x1ffU);
    uint32_t l3 = (uint32_t)((virtual_address >> 12) & 0x1ffU);

    *at(memory, root + l0 * 8U) = tables | DESC_VALID | DESC_TABLE;
    *at(memory, tables + l1 * 8U) =
        (tables + 0x1000U) | DESC_VALID | DESC_TABLE;
    *at(memory, tables + 0x1000U + l2 * 8U) =
        (tables + 0x2000U) | DESC_VALID | DESC_TABLE;
    *at(memory, tables + 0x2000U + l3 * 8U) =
        physical | DESC_VALID | DESC_TABLE;
}

static void profile_init(struct age_kernel_profile *profile)
{
    memset(profile, 0, sizeof(*profile));
    profile->magic = AGE_KERNEL_PROFILE_MAGIC;
    profile->version = AGE_KERNEL_PROFILE_VERSION;
    profile->struct_size = sizeof(*profile);
    profile->flags = AGE_KERNEL_PROFILE_HAS_KERNEL_ROOT |
                     AGE_KERNEL_PROFILE_HAS_INIT_TASK |
                     AGE_KERNEL_PROFILE_HAS_PAGE_OFFSET |
                     AGE_KERNEL_PROFILE_HAS_VMA_MODEL |
                     AGE_KERNEL_PROFILE_HAS_MODULE_MODEL;
    profile->page_shift = 12U;
    profile->levels = 4U;
    profile->va_bits = 48U;
    profile->pa_bits = 48U;
    profile->kernel_root_pa = 0x1000U;
    profile->init_task_va = kva(0x10000U);
    profile->page_offset = PAGE_OFFSET;
    profile->physical_start = 0U;
    profile->physical_end = MEMORY_SIZE;
    profile->modules_head_va = kva(0x30000U);
    profile->clock_hz = 100U;
    profile->offsets.task_tasks = 0x10U;
    profile->offsets.task_pid = 0x20U;
    profile->offsets.task_tgid = 0x24U;
    profile->offsets.task_comm = 0x40U;
    profile->offsets.task_mm = 0x28U;
    profile->offsets.task_start_boottime = 0x30U;
    profile->offsets.mm_pgd = 0x10U;
    profile->offsets.mm_mt = 0x40U;
    profile->offsets.mm_mt_root = 0x08U;
    profile->offsets.vma_vm_start = 0U;
    profile->offsets.vma_vm_end = 0x08U;
    profile->offsets.vma_vm_flags = 0x10U;
    profile->offsets.vma_vm_file = 0x18U;
    profile->offsets.file_f_inode = 0x08U;
    profile->offsets.inode_i_ino = 0x10U;
    profile->offsets.inode_i_generation = 0x18U;
    profile->offsets.inode_i_sb = 0x20U;
    profile->offsets.super_block_s_dev = 0x08U;
    profile->offsets.module_list = 0x10U;
    profile->offsets.module_name = 0x20U;
    profile->offsets.module_state = 0x60U;
    profile->offsets.module_text_base = 0x68U;
    profile->offsets.module_text_size = 0x70U;
    profile->offsets.module_data_base = 0x78U;
    profile->offsets.module_data_size = 0x80U;
    profile->offsets.module_name_size = 48U;
}

static void fixture_init(struct memory *memory)
{
    uint64_t maple = kva(0x20000U) | (1ULL << 3) | 2U;
    uint64_t module_node = kva(0x31010U);
    uint32_t generation = 9U;

    memset(memory, 0, sizeof(*memory));
    memory->epoch = 1U;
    *at(memory, 0x10010U) = kva(0x11010U);
    *at(memory, 0x11010U) = kva(0x10010U);
    *(int32_t *)&memory->bytes[0x10020U] = 1;
    *(int32_t *)&memory->bytes[0x11020U] = 123;
    *(int32_t *)&memory->bytes[0x11024U] = 123;
    *at(memory, 0x11028U) = kva(0x12000U);
    *at(memory, 0x11030U) = 770000000ULL;
    memcpy(&memory->bytes[0x11040U], "trace-target", 13U);
    *at(memory, 0x12010U) = kva(0x1000U);
    *at(memory, 0x12048U) = maple;

    memory->bytes[0x20000U + 504U] = 1U;
    *at(memory, 0x20000U + 256U) = kva(0x21000U);
    *at(memory, 0x20000U + 264U) = kva(0x22000U);
    *at(memory, 0x21000U) = 0x400000U;
    *at(memory, 0x21008U) = 0x401000U;
    *at(memory, 0x21010U) = 5U;
    *at(memory, 0x21018U) = kva(0x23000U);
    *at(memory, 0x22000U) = 0x500000U;
    *at(memory, 0x22008U) = 0x502000U;
    *at(memory, 0x22010U) = 3U;
    *at(memory, 0x23008U) = kva(0x24000U);
    *at(memory, 0x24010U) = 0x1234U;
    memcpy(&memory->bytes[0x24018U], &generation, sizeof(generation));
    *at(memory, 0x24020U) = kva(0x25000U);
    *at(memory, 0x25008U) = 0xabcdU;

    *at(memory, 0x30000U) = module_node;
    *at(memory, 0x31010U) = kva(0x30000U);
    memcpy(&memory->bytes[0x31020U], "age_bridge", 13U);
    *(uint32_t *)&memory->bytes[0x31060U] = 1U;
    *at(memory, 0x31068U) = 0xffff800000100000ULL;
    *at(memory, 0x31070U) = 0x2000U;
    *at(memory, 0x31078U) = 0xffff800000200000ULL;
    *at(memory, 0x31080U) = 0x1000U;

    install_page(memory, 0x1000U, 0x4000U, 0x400000U, 0x40000U);
    install_page(memory, 0x1000U, 0x4000U, 0x500000U, 0x50000U);
    install_page(memory, 0x1000U, 0x4000U, 0x501000U, 0x51000U);
    memcpy(&memory->bytes[0x40000U], "WATCH-ME", 8U);
}

static int test_api(void)
{
    struct memory memory;
    struct age_kernel_profile profile;
    struct age_trace_backend backend;
    struct age_trace_policy policy;
    struct age_trace trace;
    struct age_model_allocator allocator;
    struct age_api_config config;
    struct age_api *api;
    struct age_task_selector selector;
    struct age_task_info task_info;
    struct age_page_mapping mapping;
    struct age_memory_region regions[4];
    struct age_module_info module_info;
    struct age_memory_watch_request watch_request;
    struct age_event_subscription_request subscription_request;
    struct age_event events[4];
    age_object_handle_t snapshot;
    age_object_handle_t task;
    age_object_handle_t cursor = 0U;
    age_object_handle_t module;
    age_object_handle_t watch;
    age_object_handle_t subscription;
    uint64_t dropped;
    uint32_t count;
    unsigned char value[8];

    fixture_init(&memory);
    profile_init(&profile);
    memset(&backend, 0, sizeof(backend));
    backend.abi_version = AGE_TRACE_ABI_VERSION;
    backend.struct_size = sizeof(backend);
    backend.context = &memory;
    backend.read = read_memory;
    backend.write = write_memory;
    backend.live_epoch = live_epoch;
    age_trace_default_policy(&policy);
    policy.flags |= AGE_TRACE_ALLOW_PHYS_WRITE;
    CHECK(age_trace_init(&trace, &backend, &policy, &profile) == AGE_OK);
    allocator.context = NULL;
    allocator.alloc = model_alloc;
    allocator.free = model_free;
    age_api_default_config(&config);
    config.max_model_objects = 64U;
    config.max_resources = 32U;
    config.event_capacity = 16U;
    CHECK(age_api_create(&trace, &allocator, &config, &api) == AGE_OK);
    CHECK(age_api_snapshot_begin(api, OWNER, &snapshot) == AGE_OK);

    memset(&selector, 0, sizeof(selector));
    selector.abi_version = AGE_TASK_ABI_VERSION;
    selector.struct_size = sizeof(selector);
    selector.pid = 123U;
    selector.flags = AGE_TASK_REQUIRE_START_TIME;
    selector.start_time = 77U;
    CHECK(age_api_task_open(api, OWNER, snapshot, &selector, &task,
                              &task_info) == AGE_OK);
    CHECK(task_info.pid == 123U && task_info.start_boottime == 770000000ULL);
    CHECK(strcmp(task_info.comm, "trace-target") == 0);
    CHECK(age_api_task_read(api, OWNER, snapshot, task, 0x400000U,
                              value, sizeof(value)) == AGE_OK);
    CHECK(memcmp(value, "WATCH-ME", sizeof(value)) == 0);
    CHECK(age_api_vaddr_to_paddr(api, OWNER, snapshot, task, 0x400003U,
                                   &mapping) == AGE_OK);
    CHECK(mapping.physical_address == 0x40003U);
    CHECK(mapping.access & AGE_ARM64_ACCESS_WRITE);

    CHECK(age_api_memory_regions(api, OWNER, snapshot, task, &cursor,
                                   regions, 4U, &count) == AGE_OK);
    CHECK(count == 2U);
    CHECK(regions[0].start == 0x400000U && regions[0].file.valid);
    CHECK(regions[0].file.inode == 0x1234U);
    CHECK(regions[1].start == 0x500000U);
    CHECK(age_api_handle_close(api, OWNER, regions[0].vma) == AGE_OK);
    CHECK(age_api_handle_close(api, OWNER, regions[1].vma) == AGE_OK);
    CHECK(age_api_handle_close(api, OWNER, cursor) == AGE_OK);

    CHECK(age_api_module_find(api, OWNER, snapshot, "age_bridge", &module,
                                &module_info) == AGE_OK);
    CHECK(strcmp(module_info.name, "age_bridge") == 0);
    CHECK(module_info.text_size == 0x2000U);
    CHECK(age_api_handle_close(api, OWNER + 1U, module) == AGE_EINVAL);
    CHECK(age_api_handle_close(api, OWNER, module) == AGE_OK);

    memset(&subscription_request, 0, sizeof(subscription_request));
    subscription_request.abi_version = AGE_API_ABI_VERSION;
    subscription_request.struct_size = sizeof(subscription_request);
    subscription_request.event_mask = AGE_EVENT_MASK_ALL;
    CHECK(age_api_event_subscribe(api, OWNER, &subscription_request,
                                    &subscription) == AGE_OK);
    memset(&watch_request, 0, sizeof(watch_request));
    watch_request.abi_version = AGE_API_ABI_VERSION;
    watch_request.struct_size = sizeof(watch_request);
    watch_request.task = task;
    watch_request.virtual_address = 0x400000U;
    watch_request.size = 8U;
    CHECK(age_api_memory_watch(api, OWNER, snapshot, &watch_request,
                                 &watch) == AGE_OK);
    memcpy(&memory.bytes[0x40000U], "CHANGED!", 8U);
    CHECK(age_api_event_poll(api, OWNER, snapshot, subscription, events, 4U,
                               &count, &dropped) == AGE_OK);
    CHECK(count == 1U && !dropped);
    CHECK(events[0].type == AGE_EVENT_MEMORY_CHANGED);
    CHECK(events[0].watch == watch && events[0].task == task);

    ++memory.epoch;
    CHECK(age_api_task_read(api, OWNER, snapshot, task, 0x400000U,
                              value, sizeof(value)) == AGE_ESTALE);
    CHECK(age_api_snapshot_end(api, OWNER, snapshot) == AGE_ESTALE);
    CHECK(age_api_handle_close(api, OWNER, watch) == AGE_OK);
    CHECK(age_api_handle_close(api, OWNER, subscription) == AGE_OK);
    CHECK(age_api_handle_close(api, OWNER, task) == AGE_OK);
    age_api_destroy(api);
    return 0;
}

int main(void)
{
    CHECK(test_api() == 0);
    printf("age api harness: OK\n");
    return 0;
}
