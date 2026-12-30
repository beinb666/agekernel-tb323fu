/*
 * XOX 内存能力自检模块。
 *
 * 目标是把 AGE 提供给模块的内存接口逐个跑一遍，并把结果编码进入口返回值：
 * 调用方看到 `load status=0` 表示全通过，看到负数就是第一个失败步骤的状态码，
 * 因此不需要额外的日志通道就能在控制平面上区分「哪一项能力没生效」。
 *
 * 步骤与返回码：
 *   START 阶段
 *     1. memory_alloc(256, 16)     失败 -> 直接返回该状态码
 *     2. 写入/回读自有内存        不一致 -> 返回 AGE_ECORRUPT
 *     3. phys_write(临时页, 模式) 失败 -> 返回该状态码（无 kernel profile 时为 AGE_EINVAL）
 *     4. phys_read 回读并比对      不一致 -> 返回 AGE_ECORRUPT
 *     5. memory_free               失败 -> 返回该状态码
 *   全部通过返回 AGE_OK。
 */
#include "age/xox_format.h"

/* AGE 保留区内的空白页：IPC 窗口 0xAF000000 + 12 MiB，尾部 4 KiB 是启动 trace，
 * 这一页紧邻其前，固件没有使用，可当临时区做写入/回读验证。 */
/* 测试范围：1 = 只测模块堆，2 = 只测物理内存，其他值 = 两者都测。 */
#ifndef MEMTEST_MODE
#define MEMTEST_MODE 0
#endif

/* 本模块对外提供的方法：一次 ASE_OK 的 echo，用来证明 service_publish 可用。 */
static age_status_t memtest_echo(struct age_call_context *call,
                                 void *implementation_context,
                                 const void *request, size_t request_size,
                                 void *response, size_t *response_size)
{
    (void)call;
    (void)implementation_context;
    (void)request;
    if (response_size) {
        size_t capacity = *response_size;

        *response_size = request_size < capacity ? request_size : capacity;
        if (response && request && *response_size) {
            const unsigned char *source = request;
            unsigned char *target = response;
            size_t index;

            for (index = 0; index < *response_size; ++index)
                target[index] = source[index];
        }
    }
    return AGE_OK;
}

static void memtest_publish(const struct age_xox_runtime *runtime,
                            age_module_id_t module_id)
{
    struct age_service_descriptor descriptor;
    struct age_method_descriptor method;
    unsigned char *raw;
    size_t index;

    if (!runtime->service_publish)
        return;
    raw = (unsigned char *)&descriptor;
    for (index = 0; index < sizeof(descriptor); ++index)
        raw[index] = 0;
    /* 固定 UUID：b7c9c3a0-51a2-44d9-9a2e-0a2f6d4c9d31 的最后一个字节换成 0x32，
     * 与模块身份区分开，避免与 manifest 混淆。 */
    {
        static const unsigned char uuid[16] = {
            0xb7, 0xc9, 0xc3, 0xa0, 0x51, 0xa2, 0x44, 0xd9,
            0x9a, 0x2e, 0x0a, 0x2f, 0x6d, 0x4c, 0x9d, 0x32,
        };

        for (index = 0; index < 16; ++index)
            descriptor.uuid.bytes[index] = uuid[index];
    }
    descriptor.interface_version = 0x00010000U;
    descriptor.flags = AGE_SERVICE_PATCHABLE;
    descriptor.required_capabilities = 0;
    descriptor.name = "echo";
    descriptor.description =
        "echo(bytes) -> 原样回显；同步调用，method_id=1，无副作用";

    raw = (unsigned char *)&method;
    for (index = 0; index < sizeof(method); ++index)
        raw[index] = 0;
    method.method_id = 1U;
    method.implementation = memtest_echo;
    method.implementation_context = 0;

    (void)runtime->service_publish(runtime->context, module_id, &descriptor,
                                   &method, 1U);
}

#define MEMTEST_SCRATCH_PA 0xAFBFE000ULL
#define MEMTEST_PATTERN 0x4147454D454D5445ULL /* "AGEMEMTE" */
#define MEMTEST_ALLOC_SIZE 256U

#if MEMTEST_MODE != 1
static age_status_t memtest_phys_roundtrip(const struct age_xox_runtime *runtime)
{
    uint64_t value = MEMTEST_PATTERN;
    uint64_t readback = 0;
    age_status_t status;

    if (!runtime->phys_write || !runtime->phys_read)
        return AGE_ENOTSUP;
    status = runtime->phys_write(runtime->context, MEMTEST_SCRATCH_PA, &value,
                                 sizeof(value));
    if (status != AGE_OK)
        return status;
    status = runtime->phys_read(runtime->context, MEMTEST_SCRATCH_PA, &readback,
                                sizeof(readback));
    if (status != AGE_OK)
        return status;
    return readback == MEMTEST_PATTERN ? AGE_OK : AGE_ECORRUPT;
}
#endif

#if MEMTEST_MODE != 2
static age_status_t memtest_heap_roundtrip(const struct age_xox_runtime *runtime,
                                           age_module_id_t module_id)
{
    uint8_t *block = 0;
    age_status_t status;
    size_t index;

    if (!runtime->memory_alloc || !runtime->memory_free)
        return AGE_ENOTSUP;
    status = runtime->memory_alloc(runtime->context, module_id,
                                   MEMTEST_ALLOC_SIZE, 16U, (void **)&block);
    if (status != AGE_OK)
        return status;
    for (index = 0; index < MEMTEST_ALLOC_SIZE; ++index)
        block[index] = (uint8_t)(index ^ 0x5AU);
    for (index = 0; index < MEMTEST_ALLOC_SIZE; ++index) {
        if (block[index] != (uint8_t)(index ^ 0x5AU)) {
            status = AGE_ECORRUPT;
            break;
        }
    }
    {
        age_status_t release = runtime->memory_free(runtime->context, module_id,
                                                    block,
                                                    MEMTEST_ALLOC_SIZE);
        if (status == AGE_OK)
            status = release;
    }
    return status;
}
#endif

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
    if (event == AGE_XOX_PROBE)
        return runtime->heartbeat
            ? runtime->heartbeat(runtime->context, module_id)
            : AGE_ENOTSUP;
    if (event == AGE_XOX_START) {
        age_status_t status = AGE_OK;

        memtest_publish(runtime, module_id);
#if MEMTEST_MODE != 2
        status = memtest_heap_roundtrip(runtime, module_id);
        if (status != AGE_OK)
            return status;
#endif
#if MEMTEST_MODE != 1
        status = memtest_phys_roundtrip(runtime);
#endif
        return status;
    }
    if (event == AGE_XOX_TICK && runtime->heartbeat)
        return runtime->heartbeat(runtime->context, module_id);
    return AGE_OK;
}
