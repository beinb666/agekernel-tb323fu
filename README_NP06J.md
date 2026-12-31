# AGE for RedMagicOS NP06J (White Fox edition 5) on Y700 Gen 5

This port patches the supplied `boot_a.img` from:

`RedMagicOS11.5.18_NP06J（白狐-第五版）`

The hardware is a Lenovo Legion Y700 Gen 5 (TB323FU, SM8850P CanoeP,
12 GiB + 256 GiB), running a RedMagic Pad 5 Pro system port.

## Live device evidence

Read through ADB on 2026-12-31:

| Property / source | Value |
|---|---|
| `ro.product.model` | `NP06J` |
| `ro.product.device` | `PQ85P01` |
| `ro.soc.model` | `SM8850P` |
| `ro.board.platform` | `canoe` |
| `ro.boot.hwboardid` | `SM8850P_12+256_11` |
| `ro.build.display.id` | `RedMagicOS11.5.18_NP06J（白狐-第五版）` |
| `uname -r` | `6.12.30-android16-5-g1750f757fabe-ab13938768-4k` |
| `ro.boot.dtb_idx` | `12` |
| `ro.boot.dtbo_idx` | `47` |
| `ro.boot.slot_suffix` | `_a` |
| `MemTotal` | `11508664 kB` |
| `ro.boot.flash.locked` | `1` |
| `ro.boot.verifiedbootstate` | `green` |
| ADB root | unavailable in production build; no `su` binary found on shell PATH |

The bootloader-selected base DTB is index 12 of the 18 FDTs in
`vendor_boot_a.img`: Qualcomm CanoeP v2 SoC, `qcom,msm-id` `0x295` revision 2,
compatible `qcom,canoep`. It is committed as
`dist/np06j/vendor_base_idx12.dtb` for provenance.

That vendor DTB leaves `/memory/reg` zeroed for the bootloader to fill at
runtime, so it cannot be passed directly to `layout-check`. Because this
RedMagicOS build is unrooted over ADB, live `/sys/firmware/fdt` is not readable.
`dist/np06j/running.dtb` is therefore the live runtime FDT previously captured
from the same Y700 Gen 5 12 GiB TB323FU board; it supplies the real RAM banks
and reserved-memory map for the layout check.

## Boot image facts

- `boot_a.img`: 100,663,296 bytes, Android boot header v4.
- Payload kernel: 39,954,944 bytes, EFI-stub ARM64 Image.
- Kernel banner: `Linux version 6.12.30-android16-5-g1750f757fabe-ab13938768-4k`.
- Ramdisk size: 0.
- Kernel SHA-256:
  `c77d542d1620dc3d2fb94e1eaecc7384fb1884615e6d03f5a7b6a9c525fe335d`.
- Kernel is split into `dist/np06j/kernel.parts/kernel.part00..04` and
  reassembled with SHA-256 verification in Actions.

## Memory layout

| Region | Start | Size / end | Basis |
|---|---:|---:|---|
| Linux kernel window | `0xc7800000` | `0x10000000` / `0xd7800000` | Y700 Gen 5 12 GiB TB323FU geometry |
| AGE firmware window | `0xcb800000` | `0x03e00000` / `0xcf600000` | Kernel base + `0x04000000`; clear of CanoeP reservations |
| IPC control window | `0xce800000` | `0x00c00000` / `0xcf400000` | Derived from window geometry |
| XOX module heap | `0x8c0000000` | `0x1c000000` / `0x8ea000000` | High System RAM; within `0x800000000..0x900000000` |

The CanoeP vendor DTB has no `no-map` reservation in
`0xcb800000..0xcf600000`; the nearest listed reservation above it is
`xbl_ramdump_region@d7800000`. Overlay 47 adds only splash/display regions at
`0xfc800000`, outside the AGE window.

The current RedMagicOS build is production/locked and unrooted over ADB, so
the live `/proc/iomem` could not be read for this system. The kernel and AGE
window addresses therefore come from the same Y700 Gen 5 12 GiB board's
verified TB323FU layout, not from a fresh root `/proc/iomem` dump.

## Build

Workflow: `.github/workflows/build-np06j.yml`

It installs Rust stable with `aarch64-unknown-none` and Android NDK r27d,
builds with `PLATFORM=np06j AGE_FAILOVER=1`, runs `verify` and `layout-check`,
repackages padded and unpadded boot images, compiles `age_bridge` / `age_load`,
and uploads artifact `age-np06j-failover`.

Local equivalent:

```bash
cat dist/np06j/kernel.parts/kernel.part* > dist/np06j/kernel
python3 scripts/make_boot_template.py \
  --header dist/np06j/boot_header.bin \
  --output dist/np06j/boot_template.img --partition-size 100663296
make PLATFORM=np06j AGE_FAILOVER=1 -j"$(nproc)" all
make PLATFORM=np06j AGE_FAILOVER=1 verify layout-check
make PLATFORM=np06j AGE_FAILOVER=1 unsigned-boot \
  BOOT_TEMPLATE=dist/np06j/boot_template.img \
  BOOT_OUTPUT=dist/np06j/boot_np06j_age_failover.img
make PLATFORM=np06j AGE_FAILOVER=1 unsigned-boot \
  BOOT_TEMPLATE=dist/np06j/boot_template.img \
  BOOT_OUTPUT=dist/np06j/boot_np06j_age_failover_padded.img \
  BOOT_PAD_TO_TEMPLATE=1
```

## Startup and control plane

- For memory loading, use `boot_np06j_age_failover.img` with `fastboot boot`;
  this does not write `boot_a`.
- For 9008/Firehose raw write to `boot_a`, use the 100,663,296-byte
  `boot_np06j_age_failover_padded.img`.
- `AGE_FAILOVER=1` falls back to Linux if takeover fails.
- After boot, the IPC window at `0xce800000` needs a ringmap LKM built against
  this exact kernel vermagic (`6.12.30-android16-5-g1750f757fabe-ab13938768-4k`).
  Source is in `host/np06j/ringmap/`.

The current RedMagicOS installation reports a locked bootloader and no
accessible `su`; loading this unsigned AGE image or using the ringmap requires
an unlocked/authorized boot path and root on the running system.
