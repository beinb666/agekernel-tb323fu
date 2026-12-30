# AGE on TB323FU

TB323FU port of AGE (Lenovo Legion Tab Y700 Gen 5, SM8850P / canoe, 12 GiB RAM).
The platform data comes from the stock `boot_a` image, `/proc/iomem`,
`/sys/firmware/fdt`, and `uname -r` of the target unit.

## Target facts

| Item | Value |
|---|---|
| Kernel | `6.12.69-android16-6-gb133545a642b-ab15507861-4k` |
| Firmware | ZUXOS 2.5.10.055, GKI 6.12.69-android16-6 |
| Boot format | Android boot v4, 100,663,296-byte `boot_a`, `ramdisk_size=0` |
| Stock kernel size | 42,097,152 bytes (EFI-stub ARM64 Image) |
| Page size | 4 KiB |

## Memory layout

| Region | Start | Size / end | Evidence |
|---|---:|---:|---|
| Linux kernel window | `0xc7800000` | `0x10000000` / `0xd7800000` | Kernel code starts at `0xc7800000`; RAM bank ends at `0xd7800000` |
| AGE firmware window | `0xcb800000` | `0x03e00000` / `0xcf600000` | Kernel base + `0x04000000`; clear of `/proc/iomem` reservations |
| Resident limit | `0xccf80000` | - | XOX pool start derived before IPC/persist |
| Persist | `0xce780000` | `0x00080000` | `AGE_IPC_ADDR - AGE_PERSIST_SIZE` |
| IPC control window | `0xce800000` | `0x00c00000` / `0xcf400000` | 12 MiB shared window |
| DTB copy area | `0xcf400000` | `0x00200000` / `0xcf600000` | End of AGE window, before `0xcfffe000` firmware reserve |
| XOX module heap | `0x8c0000000` | `0x1c000000` / `0x8ea000000` | Free high System RAM; base >= `0x800000000`, end <= `0x900000000` |

`scripts/analyze_boot_layout.py` reports:

```text
OK: Kernel 0xc7800000+0x10000000, Arrogance 0xcb800000+0x3e00000, ModuleHeap 0x8c0000000+0x1c000000
```

## Repository additions

| Path | Purpose |
|---|---|
| `platforms/tb323fu.mk` | TB323FU addresses, window sizes, layout-check DTB argument |
| `dist/tb323fu/kernel.parts/` | Stock ARM64 kernel Image in six <=8 MiB parts; CI reassembles and SHA-256 checks `kernel` |
| `dist/tb323fu/running.dtb` | Live FDT from the unit, used by layout verification |
| `dist/tb323fu/boot_header.bin` | 4 KiB stock boot v4 header seed (metadata only) |
| `scripts/make_boot_template.py` | Builds a full-capacity synthetic template in CI, avoiding a 96 MiB binary in Git |
| `.github/workflows/build-tb323fu.yml` | GitHub Actions build, verification, packaging, and artifact upload |
| `host/tb323fu/ringmap/` | Ringmap LKM source with IPC physical address `0xce800000` |

## GitHub Actions build

The workflow runs on `workflow_dispatch` and on pushes touching the TB323FU
platform, inputs, helper, Makefile, or workflow. It:

1. installs stable Rust with the `aarch64-unknown-none` target;
2. installs Android NDK r27d and puts its Clang, `ld.lld`, and `llvm-objcopy`
   on `PATH` (GCC out-of-line atomics cannot link the freestanding inner shell);
3. synthesizes a 100,663,296-byte boot v4 template from `boot_header.bin`;
4. reassembles `dist/tb323fu/kernel` from parts and verifies its SHA-256;
5. builds with `PLATFORM=tb323fu AGE_FAILOVER=1`;
6. runs `verify` and `layout-check` against the live DTB;
7. repacks both an unpadded boot image and an EDL/raw-write padded boot image;
8. compiles `age_bridge` and `age_load` for Android arm64 with the runner NDK;
9. uploads the artifact `age-tb323fu-failover` and writes SHA-256 sums to the run summary.

Local equivalent:

```bash
export PLATFORM=tb323fu
export AGE_FAILOVER=1
cat dist/tb323fu/kernel.parts/kernel.part* > dist/tb323fu/kernel
python3 scripts/make_boot_template.py \
  --header dist/tb323fu/boot_header.bin \
  --output dist/tb323fu/boot_template.img \
  --partition-size 100663296
make PLATFORM=tb323fu AGE_FAILOVER=1 -j"$(nproc)" all
make PLATFORM=tb323fu AGE_FAILOVER=1 verify layout-check
make PLATFORM=tb323fu AGE_FAILOVER=1 unsigned-boot \
  BOOT_TEMPLATE=dist/tb323fu/boot_template.img \
  BOOT_OUTPUT=dist/tb323fu/boot_tb323fu_age_failover.img
make PLATFORM=tb323fu AGE_FAILOVER=1 unsigned-boot \
  BOOT_TEMPLATE=dist/tb323fu/boot_template.img \
  BOOT_OUTPUT=dist/tb323fu/boot_tb323fu_age_failover_padded.img \
  BOOT_PAD_TO_TEMPLATE=1
```

## Install and first boot

`boot_a` is a raw 100,663,296-byte partition. Use the padded image when
writing through 9008 Firehose; the unpadded image is only for `fastboot boot`
or a tool that accepts a short image.

1. Keep the verified stock `boot_a` backup. For this unit the known-good hash is
   `2227355d378014f67adb3c64de29c00bfe2f6f26db749b999912757ca20e0dac`.
2. In the known-good TB323FU rawprogram XML, replace only the `boot_a` payload
   with `boot_tb323fu_age_failover_padded.img`. Do not flash `vbmeta`,
   `init_boot`, `vendor_boot`, or other partitions.
3. Boot with `AGE_FAILOVER=1`; a failed takeover falls back to Linux. Prepare
   the 9008 restore path before the first write.

## On-device control plane

The firmware artifact boots AGE, but `age_bridge` also needs the ringmap LKM to
map the 12 MiB IPC window at `0xce800000`.

```bash
# Build against the exact TB323FU GKI 6.12.69-android16-6 tree/vermagic.
make -C /path/to/android16-6.12 \
  M=$PWD/host/tb323fu/ringmap ARCH=arm64 LLVM=1 modules
adb push age_ring_map.ko age_bridge age_load /data/local/tmp/
adb shell su -c 'insmod /data/local/tmp/age_ring_map.ko'
adb shell su -c 'chmod 755 /data/local/tmp/age_bridge /data/local/tmp/age_load'
adb shell su -c '/data/local/tmp/age_bridge info'
```

Expected after a successful takeover: `runtime=2`, and `ping` returns
`status=0`.

The ringmap source is included and its IPC base is already adapted, but it is
not built by the current Actions job: the GKI tree must export the unit's exact
vermagic `6.12.69-android16-6-gb133545a642b-ab15507861-4k` and symbol versions.

## Remaining port work

- Build and load the ringmap LKM against the exact TB323FU GKI tree.
- Generate `kernel_profile.bin` from matching TB323FU symbols if
  `task_open` / `process_root` are required; most other bridge operations work
  without it.
- Run the full on-device checklist from `docs/porting.md` after the first
  successful boot. No boot partition was written during repository preparation.
