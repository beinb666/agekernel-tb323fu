# Arrogance v3 to v4 Migration

## Architecture boundary

Arrogance v4 is a resident microkernel, not a Linux-hosted runtime. Linux is one
external service provider connected through a bounded shared-memory ABI.

The following components execute entirely inside Arrogance:

- Core service registry, patch transactions, fault attribution, watchdogs;
- XOX4.1 parsing, Ed25519 authentication, linking, lifecycle, and unload;
- resident arena and page-isolated executable pool with bidirectional fallback;
- EL1 page tables, cache maintenance, and W^X transitions;
- warm-reset boot ledger and crash capsule journal;
- structured resident logging with sequence and drop accounting;
- asynchronous request ownership and timeout state.
- guarded module callback dispatch, dedicated execution stacks, and recoverable
  resident exception state.
- DTB-discovered GICv3 redistributor and ARM Generic Timer deadline ownership.

Linux contains the optional LKM bridge, service adapters, and the init-managed
agent resolver. None of them allocates Arrogance memory, executes XOX entry points,
verifies XOX signatures, or owns Arrogance persistence.

## Boot transaction

1. ABL enters the outer shell at `0xA8000000`.
2. The outer shell validates the DTB and initrd ranges, adds a memreserve entry
   for `0x83000000..0x89000000`, and relocates the inner image and DTB.
3. The inner shell copies the embedded Linux image to `0xA8000000`.
4. The inner shell selects a non-boot low-capacity CPU, marks it unavailable in
   the Linux DTB, and determines the PSCI conduit.
5. PSCI `CPU_ON` starts Arrogance on `age_resident_secondary_entry`.
6. Arrogance enters EL1, installs its own identity-mapped page tables, discovers
   GICv3 and the ARM timer from the relocated DTB, initializes its private CPU
   interrupt state, Core, persistence, authentication, and the XOX executor,
   then publishes the IPC ready state.
7. The boot CPU enters Linux only after Arrogance reports ready.

The selected CPU is never presented to Linux, so Linux CPU hotplug and the
scheduler do not own the resident execution context.

## Memory ownership

| Range | Function |
| --- | --- |
| `0x83000000..age_runtime_end` | Runtime code/data, Core and exception stacks, page tables |
| `age_runtime_end..0x86B00000` | Boundary-tag general arena |
| `0x86B00000..0x88B00000` | 32 MiB contiguous-page XOX pool |
| `0x88B00000..0x88C00000` | Journaled warm-reset persistence |
| `0x88C00000..0x88DFF000` | Shared IPC region |
| `0x88DFF000..0x88E00000` | Persistent early-boot trace |
| `0x88E00000..0x89000000` | Runtime DTB |
| `0xE0000000..0xEC7F0000` | Dedicated XOX module arena |
| `0xEC7F0000..0xEC800000` | Outer/inner bootstrap stack |

The embedded kernel payload occupies reclaimable bytes after
`age_runtime_end` only until the inner shell copies it to the ABL kernel
region. Arrogance then owns that arena space.

The physical ranges remain separate so page permissions and corruption domains
stay explicit, but capacity is shared. General allocations can borrow
page-backed blocks from the XOX pool, and page-aligned XOX segments can borrow
from the arena. Allocation headers and tails carry canaries, allocator metadata
is checked before mutation, and invalid frees, corruption, allocation failure,
and bounded-lock timeout counters are exported through IPC.

ABI 4.2 adds capability-gated module allocation. Modules declaring
`AGE_CAP_DYNAMIC_MEMORY` may allocate from the high-memory arena through
`runtime->memory_alloc` and `runtime->memory_free`. Arrogance validates ownership,
enforces a configurable 192 MiB per-module quota, tracks 4096 allocations,
checks tail canaries, zeroes released memory, and reclaims remaining blocks
during unload.

The persistence store uses two alternating 32 KiB slots for each of the boot
ledger and crash capsule. Generation, checksum, and a final commit marker make
writes recoverable across warm resets. Cold-boot persistence requires a future
Arrogance-native storage driver and is intentionally not delegated to Linux.

## XOX execution

The loader transaction is:

1. Parse bounds and authenticate the signed XOX4.1 prefix.
2. Allocate page-isolated text, rodata, and data/bss spans from the Arrogance page
   pool with `RW+NX` permissions.
3. Register module identity and watchdog state in Core.
4. Acquire declared UUID/version service imports.
5. Apply validated AArch64 relocations.
6. Clean text to PoU, invalidate instructions, and seal text `RO+X` and rodata
   `RO+NX`; data remains `RW+NX`.
7. Run `PROBE`, `INIT`, patch commit, and `START` through a module-bound runtime.
8. On failure or unload, remove owned resources and module-heap allocations,
   restore executable pages to `RW+NX`, zero them, and return them to their
   allocator.

ABI 4.4 adds an isolated image-replacement transaction:

1. Authenticate a different build identity with the same module UUID.
2. Cancel queued asynchronous work and reject the update while a claimed
   request still references the old module.
3. Quiesce the old image and optionally export up to 1 MiB of Arrogance-owned
   state when both manifests set `AGE_XOX_MANIFEST_STATEFUL_UPDATE`.
4. Load, initialize, import state into, and start the candidate.
5. Hand over every old service in place so existing references retain their
   slot; reject candidates that omit an old service.
6. Atomically remove old-module patches, then stop, finalize, zero, and unmap
   the retired image.
7. On pre-commit failure, remove candidate patches, restore all service
   snapshots and patch-ledger fields, discard the candidate, and restart the
   old image.

ABI 4.3 sends lifecycle entry points, service methods, and patch callbacks
through a common guarded executor. Each nested call depth receives a separate
128 KiB stack between unmapped 4 KiB guard pages. The resident exception vector
saves all general registers on a dedicated 64 KiB exception stack; a
synchronous fault whose PC belongs to the active module returns through a
validated recovery frame, records ESR/FAR/PC/LR/SP, and quarantines the module.
Stack redzones and elapsed watchdog deadlines are checked before the stack is
zeroed and reused.

The non-secure physical timer now enforces the same deadline in hardware. An
interrupt taken in module text restores the guarded recovery frame and
quarantines the module. If the interrupt lands in a resident runtime gate,
Arrogance retries at 1 ms intervals for a bounded 1000-event grace window; failure
to return to module text is treated as a fatal resident invariant instead of
an unbounded callback.

This remains fault containment for accidental XOX failures, not the final
privilege boundary. Modules still execute at EL1 and can deliberately mask
interrupts or alter privileged state. EL0/SVC runtime gates, per-module user
mappings, and DMA/IOMMU ownership remain the next hardware-isolation phase.

The resident page pool keeps allocator metadata outside pages whose permissions
change. This avoids the metadata alias and write-fault problems caused by
sealing sub-page allocations from a general heap.

## Linux bridge

`host/linux-6.12/lkm/age_linux_lkm.c` maps the IPC carveout with
`MEMREMAP_WB`, matching Arrogance's Normal Write-Back mapping. A serialized control
mailbox handles information, XOX lifecycle, stable-boot marking, and service
calls. A second mailbox carries Arrogance-to-Linux asynchronous service requests.
IPC ABI version 6 exposes cursor-based resident log retrieval, unified memory
statistics, borrowing counters, allocator health counters, response sequence
validation, timer deferral and unexpected/spurious-interrupt telemetry, and
timeout cancellation that restores the control mailbox. It also exposes the
`AGE_IPC_XOX_UPDATE` request, atomic-update feature bit, and update
attempt/failure counters. Linux supplies the old module ID and candidate image;
all replacement, rollback, state migration, and resource ownership changes
remain inside Arrogance.

Linux adapters register copied method tables and an owner module. The bridge
pins the owner during a call and uses bounded copied request/response buffers.
No Linux virtual address is written into shared memory.

The init-managed `host/android-agent/` ELF is a separate control-plane
resolver. Arrogance sends a fixed-width process/module command through its
reserved mailbox; the agent reads procfs and ELF metadata and returns a
generation-tagged module range. XOX validates that response before any future
resident memory operation. The agent does not provide Linux services or carry
the XOX data path.

ABI 4.5 adds `runtime->agent_resolve()` and the fixed 4 KiB agent mailbox. An
XOX requiring ABI 4.5 can submit a PID/process-name plus module-name selector
and receives the generation-tagged process start time, module range, and ELF
build-id. ABI 4.4 images remain loadable when they do not use this method.

ABI 4.6 adds `runtime->phys_read()` and `runtime->translate()`. The resident
owns a one-page Normal-WB mapping window and supplies all physical reads to
the pure ARM64 4 KiB page-table walker. `age_kernel_profile` carries the
validated VA/PA geometry, kernel root, build-id, and offline-derived offsets;
the Linux-side agent continues to resolve only process/module metadata.

ABI 4.7 adds `runtime->kernel_profile_install()` and
`runtime->process_root()`. After profile installation, resident traverses the
kernel task list using the supplied offsets and returns the selected task's
`mm->pgd` physical address. The traversal remains independent of the Linux
service bridge.

ABI 4.8 adds `runtime->phys_write()`, using the same profile-bounded mapping
window and cache-cleaning path as resident physical reads.

ABI 4.9 splits memory introspection into three layers:

- Arrogance Trace Core owns physical access, VA translation, profile validation,
  snapshot epochs, cross-page transfers, permission checks, and failure
  semantics.
- Kernel Model converts profile-described kernel memory into opaque task, mm,
  VMA, module, file-identity, and page-mapping objects. Raw kernel pointers stay
  inside the model registry.
- Arrogance API exposes owner-bound generation handles, region/module iterators,
  VA-to-PA queries, memory watches, and event subscriptions to XOX.

Profile 1.2 keeps the 1.1 prefix compatible and appends optional VMA and module
layout fields. VMA enumeration walks the ARM64 Maple Tree from `mm_mt`; module
enumeration walks the profile-supplied module-list head. A backend may provide
a live epoch for strict snapshot validation. Without one, snapshots retain
Trace/profile consistency and are marked best-effort for concurrent Linux
memory changes. Memory watches use bounded incremental hashing and emit ordered
change, unavailable, and recovered events when the subscriber polls.

Profile generation is now reproducible from a DWARF-enabled target kernel:

```bash
python3 scripts/make_kernel_profile.py \
  --vmlinux /path/to/vmlinux \
  --btf-json /path/to/vmlinux.btf.json \
  --physical-end 0x100000000 \
  --kernel-root-pa 0x12345000 \
  --page-offset 0xffff800000000000 \
  --output /tmp/age-profile.bin
```

`examples/xox/diagnostic` embeds this wire image and exercises profile install,
snapshot lifetime, task/VMA/module lookup, translation, read, watch, and event
polling during module startup.

ABI 4.10 gives the asynchronous queue a scheduler policy without changing
existing submit/take callers. Priorities range from 0 through 7, equal
priorities are FIFO, and `age_async_claim_next_for_worker()` atomically assigns different
tickets to configured workers. Module/service cancellation remains blocked
while any worker owns a claim.

ABI 4.11 appends `runtime->query_interface()` and freezes the existing runtime
vtable. `age_memory_ops_v1`, `age_scheduler_ops_v1`, and
`age_process_ops_v1` have stable UUIDs, versions, sizes, and append-only
layouts. Unknown UUIDs return `AGE_ENOENT`;
known interfaces with an incompatible requested version return
`AGE_EVERSION`. Existing runtime callbacks remain populated for older XOX
images.

`age_process_ops_v1` maps every XOX module to exactly one owner-scoped process
domain and provides generation-tagged thread handles beneath it. The
cooperative scheduler selects the highest priority runnable thread and
preserves FIFO order among equal priorities. A thread entry runs one guarded
step and can yield, sleep, park on a module-defined key, or exit. Keyed
`park/unpark` is the only synchronization mechanism in Core; event, semaphore,
mutex, and other policies remain updatable XOX-side libraries. Unload and
failed-load cleanup release all owner threads before module memory is unmapped.

Priority selection, worker configuration, enqueue sequencing, and claim cursor
state now live in `age_scheduler.c`. The async module owns request lifecycle
and delegates only policy decisions. The build generates and includes `.d`
files for C and assembly objects, and the host ABI harness pins runtime and
interface offsets with compile-time assertions.

The Android common integration lives in `../android-common-6.12/drivers/age`
and is controlled by `CONFIG_AGE_LINUX_BRIDGE=m`.

## Source target

The common source target is AOSP branch `android16-6.12`, commit
`105b5745f1d771060aa9fb7f75821f69bb2298fd`. The repository's embedded `kernel`
is now the 4 KiB-page ARM64 Image extracted from the supplied Android boot v4
image and reports
`6.12.38-android16-5-g844001fb8721-ab14552068-4k`. Building the Arrogance LKM still
requires the matching Android KMI/module-signing environment for that kernel.

## Legacy mapping

| v3 component | v4 destination |
| --- | --- |
| Linux-hosted Core and `aged` | Dedicated resident CPU |
| Linux `execmem` executor | Arrogance page pool and EL1 MMU |
| Global Linux API table | UUID/versioned Linux services over IPC |
| Linux persistence callbacks | Arrogance warm-reset journal |
| Linux signature callback | Resident Monocypher Ed25519 verifier |
| Dynamic executable pool | Page-isolated resident XOX pool |
| kallsyms/PLT binding | Signed imports and explicit relocations |
| LSM/syscall/ftrace/kprobe access | Capability-scoped Linux adapters |
