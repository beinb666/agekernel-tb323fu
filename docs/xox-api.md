# AGE 开发者 API 参考

本文面向两类接入方：

- **模块开发者**：写一个 `.xox`，装进 AGE 里跑；
- **控制端开发者**：写 APK / 脚本，通过 IPC 控制 AGE、装载模块、读写内存。

文中所有结构体都在 `include/age/` 下，字段顺序即 ABI 布局，不要自行调整顺序或插入字段。版本号是 `age_version(major, minor) = (major << 16) | minor`，当前 ABI 为 **4.12**（`0x0004000C`）。

---

## 1. 模块镜像格式（.xox）

```
+----------------+ 0
|  header (168B) |
+----------------+ header_size
|  text          |  代码，镜像内偏移 0 对应模块内 VA 0
+----------------+
|  rodata        |
+----------------+
|  data          |
+----------------+
|  manifest      |  身份、能力、看门狗
+----------------+
|  patch table   |  可选
|  import table  |  可选
|  relocation    |  可选
+----------------+
|  signature     |  可选，长度可为 0
+----------------+ image_size
```

关键约束（由 `xox/age_xox_image.c` 强制）：

- `magic = 0x34584F58`，`format_version = 4.1`，`architecture = AARCH64`；
- `image_size` 必须等于文件长度；
- `entry_offset < text_size` 且 4 字节对齐；
- 各区域按对齐要求（text 16、其余 8）排列且互不重叠；
- **签名为可选**：`signature_size = 0` 时 `signature_offset` 必须等于文件长度。镜像带签名且宿主声明具备验签能力时才会校验，验签失败仍然拒绝加载。

生成方式：

```bash
cd examples/xox/minimal
make            # 产出 module.xox（默认不签名）
make signed SIGNING_KEY=path/to/key.pem   # 可选：追加 Ed25519 签名
```

三个示例的构建前提：

| 示例 | 命令 | 说明 |
|---|---|---|
| `minimal` | `make` | 最小心跳模块，直接可用 |
| `memtest` | `make` / `make MODE=1` / `make MODE=2` | `MODE=1` 只测模块堆，`MODE=2` 只测物理内存，默认两者都测 |
| `diagnostic` | `make PROFILE_BIN=profile.bin DIAGNOSTIC_PID=<pid>` | 需要 256 字节 kernel profile 才能构建 |

### manifest

```c
struct age_xox_manifest {
    struct age_identity identity;   /* uuid + build_hash[32] */
    char name[AGE_NAME_MAX];        /* ≤15 可见字符，用于进程/日志显示 */
    uint64_t capabilities;          /* AGE_CAP_* 位图 */
    uint64_t watchdog_timeout_ns;   /* 必须非 0 */
    uint32_t flags;                 /* AGE_XOX_MANIFEST_STATEFUL_UPDATE */
    uint32_t reserved;
};
```

能力位（`include/age/xox_abi.h`）：

| 位 | 名称 | 含义 |
|---|---|---|
| 0 | `AGE_CAP_PUBLISH_SERVICE` | 允许 `service_publish` |
| 1 | `AGE_CAP_PATCH_MODULE` | 允许提交 patch |
| 4 | `AGE_CAP_DYNAMIC_MEMORY` | 允许 `memory_alloc/free` |
| 其余 | `AGE_CAP_LINUX_*` | 预留给 Linux 侧能力 |

---

## 2. 模块入口与生命周期

```c
age_status_t age_xox_entry(const struct age_xox_runtime *runtime,
                           age_module_id_t module_id,
                           uint32_t event,
                           const void *payload,
                           size_t payload_size);
```

入口必须放在 `.text.entry` 段（`module.ld` 已保证其位于 text 偏移 0），签名固定为上面 5 个参数。

### 事件

| 事件 | 值 | 何时触发 | 要求 |
|---|---|---|---|
| `AGE_XOX_PROBE` | 1 | 装载早期，用于自检 ABI | 返回非 0 则装载失败 |
| `AGE_XOX_INIT` | 2 | 建立资源 | 不要在这里长时间占用 |
| `AGE_XOX_START` | 3 | 模块正式运行 | 第一条心跳通常在这里发 |
| `AGE_XOX_TICK` | 9 | **周期性**（resident 每 100 ms 投递一次） | 用于续期看门狗、跑周期任务 |
| `AGE_XOX_QUIESCE` | 4 | 更新/卸载前要求停下工作 | |
| `AGE_XOX_STOP` | 5 | 停止 | |
| `AGE_XOX_FINI` | 6 | 释放资源 | |
| `AGE_XOX_UPDATE_EXPORT/IMPORT` | 7 / 8 | 状态迁移 | 仅 `STATEFUL_UPDATE` 模块用 |

**看门狗契约**：`watchdog_timeout_ns` 非 0 时，模块必须在超时窗口内至少调用一次 `runtime->heartbeat()`。因为 `START` 返回后只有 `TICK` 能把代码送进模块，所以**处理 `TICK` 并在其中 heartbeat 是必须的**，否则模块会被隔离（`state = 4`），不会影响整机。

最小可用骨架：

```c
age_status_t age_xox_entry(const struct age_xox_runtime *runtime,
                           age_module_id_t id, uint32_t event,
                           const void *payload, size_t payload_size)
{
    (void)payload; (void)payload_size;
    if (!runtime || runtime->abi_version != AGE_XOX_ABI_VERSION || !id)
        return AGE_EINVAL;
    if (event == AGE_XOX_START || event == AGE_XOX_TICK)
        return runtime->heartbeat(runtime->context, id);
    return AGE_OK;
}
```

---

## 3. 模块可用的运行时 API（35 项）

`struct age_xox_runtime` 由固件填充，字段全部为函数指针，第一项是 `abi_version`，第二项是 `struct_size`。**调用前先校验 `abi_version`**，不匹配就返回 `AGE_EINVAL`。

### 3.1 心跳与故障

| 成员 | 说明 |
|---|---|
| `heartbeat(context, module_id)` | 续期看门狗。成功返回 `AGE_OK` |
| `panic(context, fault)` | 主动上报故障（`struct age_fault_report`），会让核心进入 panic 流程，慎用 |

### 3.2 内存

| 成员 | 说明 |
|---|---|
| `memory_alloc(ctx, module_id, size, alignment, void **out)` | 从模块堆分配，需 `AGE_CAP_DYNAMIC_MEMORY`；单模块上限 32 MiB |
| `memory_free(ctx, module_id, address, size)` | 必须传回**同一 size** |

模块堆是独立区域（plr110 上 448 MiB，总池），失败返回 `AGE_ENOMEM`；越界或重复释放会被记账并可能隔离模块。

### 3.3 物理内存与地址转换

| 成员 | 说明 |
|---|---|
| `phys_read(ctx, pa, buf, size)` | 从物理地址读；走 AGE 的线性预映射，运行期无 TLB 操作 |
| `phys_write(ctx, pa, buf, size)` | 同上，写入 |
| `translate(ctx, config, root_pa, va, out)` | 用给定根页表做一次 VA→PA 遍历 |
| `vaddr_to_paddr(ctx, snapshot, task, va, mapping)` | 用目标进程页表换算 |

物理读写可寻址范围：装了 kernel profile 用 profile 范围，否则用平台默认窗口（plr110 为 `0x80000000..0xC00000000`）。地址越界返回 `AGE_EINVAL`。

### 3.4 进程 / 任务 / 内存枚举

| 成员 | 说明 |
|---|---|
| `snapshot_begin(ctx, out)` / `snapshot_end(ctx, h)` | 建立一个一致性视图；期间枚举结果稳定 |
| `task_open(ctx, snapshot, pid, out)` | 按 pid 打开任务句柄 |
| `task_read(ctx, snapshot, task, va, buf, size)` / `task_write(...)` | 读写目标进程虚拟内存 |
| `memory_regions(ctx, snapshot, task, cursor, entries, cap, count)` | 遍历 VMA，游标推进 |
| `process_self(ctx, out)` / `process_info(ctx, process, out)` | 当前模块的进程信息 |
| `process_root(ctx, out)` | 取内核根页表的物理地址（需 kernel profile） |

### 3.5 模块枚举

| 成员 | 说明 |
|---|---|
| `module_find(ctx, identity, out)` | 按身份查已加载模块 |
| `module_iterate(ctx, cursor, out_array, cap, count)` | 遍历已加载模块 |

### 3.6 服务（模块对外提供 API）

| 成员 | 说明 |
|---|---|
| `service_publish(ctx, module_id, descriptor, methods, count)` | 发布服务；需 `AGE_CAP_PUBLISH_SERVICE`。可在 `START` 里调用（模块自身入口不构成 service call 帧） |
| `service_unpublish(ctx, module_id, uuid, major)` | 取消发布 |
| `service_acquire(ctx, module_id, uuid, min_version, ref)` | 获取其他模块的服务句柄 |
| `service_call(ctx, ref, method_id, req, req_size, resp, resp_size)` | 同步调用 |
| `query_interface(ctx, uuid, out)` | 查询接口版本 |

`name` 与 `description` 字段**必填**，否则发布返回 `AGE_EINVAL`。`name` ≤ 31 字节（方法/接口名），`description` ≤ 95 字节，写清作用与调用方式；两者会经 `AGE_IPC_SERVICE_LIST` 透传到控制平面，并在导出 API 文档时原样输出。方法描述符：

```c
struct age_method_descriptor {
    uint32_t method_id;
    uint32_t flags;
    age_method_fn implementation;
    void *implementation_context;
};
```

### 3.7 异步

| 成员 | 说明 |
|---|---|
| `async_submit(ctx, ref, method_id, req, size, resp_cap, ticket)` | 异步提交服务调用 |
| `async_submit_priority(...)` | 带优先级的版本 |
| `async_take(ctx, ticket, resp, size)` | 取结果，未完成返回 `AGE_EPENDING` |

### 3.8 事件与句柄

| 成员 | 说明 |
|---|---|
| `event_subscribe(ctx, request, out)` | 订阅（模块加载、故障、内存变更等） |
| `event_poll(ctx, subscription, out_array, cap, count)` | 取事件 |
| `handle_close(ctx, handle)` | 关闭任意句柄（task / snapshot / cursor / subscription） |

### 3.9 线程

`thread_create / thread_info / thread_yield / thread_sleep / thread_park / thread_unpark / thread_exit`。

线程由 resident 的调度器驱动（`age_thread_dispatch`，随主循环推进），适合做轮询型工作；不要在 `thread_create` 的回调里阻塞。

### 3.10 补丁与 AGE service hook

`patch_begin / patch_stage / patch_commit / patch_remove`，需要 `AGE_CAP_PATCH_MODULE`。补丁以事务方式提交，失败会整体回滚；它挂接的是 `AGE_SERVICE_PATCHABLE` 服务的方法，不是 Linux 内核 text hook。

`examples/xox/hook-service/` 提供可独立加载的 XOX service-hook 模块示例：它包装 `memtest.roundtrip` 的 `echo` 方法，并发布 `age.hook.stats` 统计服务。用 `make hook-service-xox` 构建；设备上先加载 `memtest/module.xox`，再加载 `hook-service/module.xox`。卸载 hook 模块时，XOX loader 会移除该模块拥有的 patch 和服务。

模块回调经过 resident guarded executor。回调异常或超时会 quarantine 该 hook 模块；service dispatcher 跳过非 ACTIVE patch layer，继续其他 layer 或原服务。该隔离不覆盖 AGE core/resident 本身，也不允许 hook 回调任意写内核代码。

Linux 内核函数入口/函数指针 hook（跨 CPU rendezvous、文本写保护、指令重定位、缓存同步）尚未实现，不能把 AGE service hook 与它混为一谈。

### 3.11 内存监视

`memory_watch(ctx, request, out)` 目前是**轮询式内容监视**：记录 `(task, va, size)` 并计算哈希，后续可比较是否变化。它不是访问断点，不产生 trap。

---

## 4. 控制平面（IPC）

控制平面是固件与 root 进程之间的共享内存窗口：

```
0xAF000000  control_data (8 MiB)   —— 大块请求/响应载荷
            mailbox (struct age_ipc_mailbox)
            control_ring (32 × 4 KiB)
            ...
0xAFBFF000  boot trace (4 KiB)
```

两种提交方式：

1. **ring**：每槽 4 KiB 载荷，适合小请求（PING / GET_INFO / XOX_LIST 等）；
2. **mailbox**：请求与响应都放在 `control_data`，适合大块数据（模块镜像、物理读写）。

### 4.1 操作码

| 值 | 操作码 | 请求 | 响应 |
|---|---|---|---|
| 1 | `AGE_IPC_PING` | 空 | 空 |
| 2 | `AGE_IPC_GET_INFO` | 空 | `struct age_ipc_info`（320B） |
| 3 | `AGE_IPC_XOX_LOAD` | 模块镜像 | `age_module_id_t` |
| 4 | `AGE_IPC_XOX_UNLOAD` | `age_module_id_t` | 空 |
| 5 | `AGE_IPC_MARK_STABLE` | 空 | 空 |
| 6 | `AGE_IPC_SERVICE_CALL` | `age_ipc_service_call` + 请求体 | 服务响应 |
| 7 | `AGE_IPC_ASYNC_SERVICE_REGISTER` | `age_ipc_async_service` + 方法表 | 空 |
| 8 | `AGE_IPC_ASYNC_SERVICE_UNREGISTER` | uuid + 主版本 | 空 |
| 9 | `AGE_IPC_LOG_READ` | 读日志请求 | 日志记录数组 |
| 10 | `AGE_IPC_XOX_UPDATE` | `age_ipc_xox_update` + 镜像 | 新 `age_module_id_t` |
| 11 | `AGE_IPC_XOX_LIST` | `age_ipc_xox_list_request` | 头部 + `age_xox_module_info[]` |
| 12 | `AGE_IPC_SERVICE_LIST` | 头部（`max_entries`） | 头部 + `age_ipc_service_info[]` |
| 13 | `AGE_IPC_PHYS_READ` | `age_ipc_phys_request` | 原始字节 |
| 14 | `AGE_IPC_PHYS_WRITE` | `age_ipc_phys_request` + 字节 | 空 |

### 4.2 关键结构

```c
struct age_ipc_info {            /* 320 字节，GET_INFO 返回 */
    uint32_t abi_version;        /* 0x0004000B */
    uint32_t runtime_state;      /* 0 = RESET, 1 = BOOTING, 2 = READY, 3 = PANIC */
    uint64_t boot_generation;
    uint64_t resident_mpidr;
    uint64_t linux_provider_module;
    ...                          /* 内存池、计数器、feature_flags、last_module_fault */
};

struct age_ipc_phys_request {    /* opcode 13 / 14 */
    uint64_t physical;
    uint32_t size;               /* ≤ AGE_IPC_PHYS_MAX = 1 MiB */
    uint32_t reserved;           /* 必须为 0 */
};

struct age_ipc_service_info {    /* SERVICE_LIST 条目 */
    struct age_uuid uuid;
    uint32_t interface_version;
    uint32_t provider_module;
    uint32_t method_count;
    uint32_t flags;
};
```

### 4.3 状态码

`include/age/types.h` 的 `age_status_t`：

| 值 | 名称 | 常见原因 |
|---|---|---|
| 0 | `AGE_OK` | |
| -1 | `AGE_EINVAL` | 参数/范围非法（物理地址越界最常见） |
| -2 | `AGE_ENOMEM` | 模块堆不足 |
| -3 | `AGE_ENOENT` | 模块/服务/任务不存在 |
| -4 | `AGE_EEXIST` | 同身份模块已在运行 |
| -5 | `AGE_EBUSY` | 邮箱被占用、更新进行中 |
| -6 | `AGE_EPERM` | 能力不足（缺 capability） |
| -7 | `AGE_EVERSION` | ABI / 接口版本不匹配 |
| -8 | `AGE_EQUARANTINED` | 模块已被隔离 |
| -10 | `AGE_ENOSPC` | 响应缓冲区不足 |
| -12 | `AGE_ETIMEOUT` | resident 未在期限内响应 |
| -14 | `AGE_ENOTSUP` | 该能力未实现 |
| -15 | `AGE_ECORRUPT` | 镜像/结构校验失败 |

---

## 5. 从 userspace 接入（推荐路径）

`host/age-ring/age_bridge.c` 是一个可直接复用的参考实现：以 root 运行，打开 AGE 设备节点、mmap 窗口、提供命令行子操作。

```bash
age_bridge info                          # GET_INFO
age_bridge status                        # 结构化 k=v（供 UI 解析）
age_bridge list                          # XOX_LIST
age_bridge services                      # SERVICE_LIST
age_bridge load <path.xox>               # XOX_LOAD
age_bridge unload <id>                   # XOX_UNLOAD
age_bridge maps <pid> [filter]           # /proc/<pid>/maps
age_bridge base <pid> <name>             # 某模块的映射基址
age_bridge paof <pid> <va>               # VA→PA（pagemap）
age_bridge peek <pid> <va> <len>         # 按 VA 读（内部逐页解析 PA）
age_bridge chain <pid> <va> <len> [off…] # 指针链跟随
age_bridge physpeek <pa> <len>           # 按 PA 读
age_bridge physbench <pa> <len> <iters>  # 读吞吐基准
```

设备节点不再常驻：模块注册的是独立 chrdev（plr110 上 **major 233, minor 0**），bridge 每次运行 `mknod /dev/.agx` → `open` → `unlink`，`/dev` 里不留条目。

### APK 侧

`host/age-apk/` 提供一个无 Gradle 的控制器（javac + d8 + aapt2 + apksigner），三件事：

1. 用 `su` 部署并调用 bridge；
2. 通过有序广播接受 adb 指令（`dev.age.controller.STATUS / LIST / INSTALL / UNLOAD / DEPLOY / PING`），权限绑定 `android.permission.DUMP`；
3. 展示运行状态、模块列表与 API 能力统计。

---

## 6. 约束与常见坑

- **模块名 ≤ 15 字符**（`comm` 限制），`name` 里不要放空格。
- `TICK` 频率约 10 Hz，单次 `TICK` 里不要做重活；超过 `watchdog_timeout_ns` 会被判超时并隔离。
- 同一身份（uuid + build_hash）的模块不能同时装载两份，重复装载返回 `AGE_EEXIST`。
- `AGE_IPC_CONTROL_DATA_SIZE` 为 8 MiB，但 `age_bridge` 单次物理读写上限是 1 MiB（`AGE_IPC_PHYS_MAX`）。
- 物理读写地址必须落在平台窗口内；`phys_write` 写进 MMIO 空洞会打到外设，务必先确认目标地址属于 RAM。
- 未安装 kernel profile 时，需要 `init_task` 的接口（`process_root`、`task_open` 等）不可用。
