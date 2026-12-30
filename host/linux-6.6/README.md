# Linux 6.6 Ring Map (Android 15 GKI / KCFI + PAC + MODVERSIONS)

`ringmap/age_ring_map.c` is the Linux 6.6 counterpart of
`host/linux-6.12/ringmap/age_ring_map.c`. It registers a private character
device (default major `233`, minor `0`, name `msm_smem`) that maps the AGE
shared IPC window (`AGE_IPC_PHYS`, `AGE_IPC_SIZE`) into a single `CAP_SYS_ADMIN`
process, then unlinks itself from `/sys/module` and the kernel module list.

## Option 1: Standard Kbuild (with Linux 6.6 kernel tree)

```bash
make -C /path/to/android15-6.6 \
    M=$PWD/host/linux-6.6/ringmap \
    ARCH=arm64 LLVM=1 \
    EXTRA_CFLAGS="-DAGE_IPC_PHYS=0xAF000000ULL -DAGE_IPC_SIZE=0xC00000ULL" \
    modules
```

Runtime overrides are also exposed via module parameters `ipc_phys`, `ipc_size`,
`major`, and `hide` (set `hide=0` when debugging so `rmmod` remains possible).

## Option 2: Standalone Out-of-Tree Build (No Kernel Source Required)

Android 15 GKI 6.6 kernels enable `CONFIG_MODVERSIONS`, `CONFIG_CFI_CLANG`
(strict KCFI), and `CONFIG_ARM64_PTR_AUTH`. `ringmap/standalone/` builds a
loadable `age_ring_map.ko` using only Android NDK Clang and three artifacts
pulled from the target device:

1. `/sys/kernel/btf/vmlinux` (`vmlinux.btf`) — exact struct offsets;
2. Unpacked `kernel` image from `boot.img` — `__ksymtab`/`__kcrctab` CRCs;
3. One or more stock `.ko` files (e.g. `6lowpan.ko` + `msm_drm.ko`) —
   `vermagic`, `module_layout` CRC, and KCFI type hashes.

```bash
cd host/linux-6.6/ringmap/standalone
python3 extract_gki_abi.py \
    --btf ../../../../dist/tb322fc/vmlinux.btf \
    --kernel ../../../../dist/tb322fc/kernel \
    --ko ../../../../dist/tb322fc/6lowpan.ko \
    --ko ../../../../dist/tb322fc/msm_drm.ko \
    --ipc-phys 0xAF000000 --ipc-size 0xC00000 --major 233 \
    --out-dir generated
make ABI_DIR=generated
```

Push and load on device:

```bash
adb push age_ring_map.ko /data/local/tmp/age/
adb shell su -c "insmod /data/local/tmp/age/age_ring_map.ko"
adb shell su -c "/data/local/tmp/age_bridge info"
```
