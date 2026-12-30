# Linux 6.12 Bridge

Arrogance Core does not run inside Linux. The firmware reserves a dedicated CPU
and the physical range `0x83000000..0x89000000`; Core, XOX loading, Ed25519
verification, the arena, the boot ledger, and watchdog execution stay in that
resident environment.

`lkm/age_linux_lkm.c` is the Linux boundary. It maps the 2 MiB shared window
at `0x88c00000` with `memremap(..., MEMREMAP_WB)`, exposes control RPC helpers,
dispatches asynchronous Linux service calls on a Linux kthread, and snapshots
the independent 4 KiB early-boot trace at the end of the mapping. Linux pointers
and Linux structures do not cross the shared-memory ABI.

## Out-of-tree build

```bash
make -C /path/to/android-common-6.12 \
    M=$PWD/host/linux-6.12/lkm \
    ARCH=arm64 LLVM=1 modules
```

The module parameters `ipc_phys_addr` and `ipc_region_size` override the
firmware defaults when the carveout layout changes. `rpc_timeout_ms` controls
the serialized control-channel deadline.

For the checked-out common tree, the bridge is integrated under
`drivers/age/` and selected by `CONFIG_AGE_LINUX_BRIDGE`. It remains an
ordinary module; the Arrogance Core and executor are not linked into Linux.

## Service adapters

Linux facilities are registered with
`age_linux_async_service_register_this_module()`. Each method receives copied
request data and writes into a bounded copied response buffer. The bridge pins
the owner module while a handler is executing.

Synchronous Linux callers can use `age_linux_service_call()` for resident
services. XOX lifecycle operations use `age_linux_xox_load()` and
`age_linux_xox_unload()`. `age_linux_xox_update()` requests an authenticated
same-UUID image replacement and returns the new module ID; service handover,
patch rollback, optional state migration, and old-image retirement occur inside
Arrogance, not in the LKM. `age_linux_log_read()` retrieves cursor-based copies
from Arrogance's resident log ring and reports records overwritten since the last
cursor.

`age_linux_boot_trace_read()` does not issue an RPC. It returns the persistent
outer, manifest, DTB, kernel-copy, PSCI, resident-ready, failure, and Linux
handoff records directly from the reserved trace page.
The bridge also exposes the snapshot as
`/sys/kernel/debug/arrogance/boot_trace` when debugfs is available.

IPC v6 / ABI 4.8 information replies also expose recovered XOX exception,
watchdog deadline, module-stack corruption, deferred-timer, and
unexpected/spurious-IRQ counters, XOX update attempts/failures, and the last
captured fault. The bridge only reports these fields;
GIC/timer ownership, exception recovery, and quarantine remain inside the
resident microkernel.
