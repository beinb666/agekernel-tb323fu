# Lenovo Legion Tab Y700 Gen 5 (TB323FU / SM8850P / canoe, 12 GiB RAM)
# Port derived from platforms/tb322fc.mk (Y700 Gen 4) and the live TB323FU dump:
#   - /proc/iomem: Kernel code 0xc7800000-0xc992ffff, Kernel data 0xc9dd0000-0xca0dffff
#   - DTB /memory: c4800000-d77fffff System RAM bank -> kernel window 0xc7800000..0xd7800000
#   - /proc/iomem: 8 KiB firmware reserve at 0xcfffe000 (offset +0x87fe000);
#     runtime initrd/reservations start at 0xd2400000 (offset +0xac00000)
#   - AGE window 0xcb800000..0xcf600000 (offset +0x04000000..+0x07e00000) is
#     clear of all iomem reservations on this dump (10 MiB clearance before
#     0xcfffe000, 0x1720000 gap after kernel data end 0xca0e0000).
#   - High System RAM 0x8c0000000-0xaffffefff; 0x8c0000000..0xaea938000 is free,
#     so the 448 MiB module heap follows the tb322fc geometry unchanged.
# NOTE: first-pass layout from /proc/iomem + /sys/firmware/fdt; validate with
#       layout-check and only test through `fastboot boot` with AGE_FAILOVER=1.
KERNEL_IMAGE ?= dist/tb323fu/kernel
KERNEL_BASE_ADDR := 0xC7800000
KERNEL_REGION_SIZE := 0x10000000
MAX_KERNEL_SIZE := 0x04000000

AGE_LOAD_ADDR := 0xCB800000
AGE_STAGE_SIZE := 0x03E00000
AGE_RESIDENT_LIMIT := 0xCCF80000
AGE_INNER_LIMIT := 0xCE780000

# Pool geometry inside 0xCB800000..0xCF600000 (same relative offsets as tb322fc).
# Derived: DTB=0xCF400000, IPC=0xCE800000, persist=0xCE780000, XOX pool=0xCCF80000.
AGE_DTB_CAPACITY := 0x00200000
AGE_IPC_SIZE := 0x00C00000
AGE_PERSIST_SIZE := 0x00080000
AGE_XOX_POOL_SIZE := 0x01800000
AGE_MODULE_MEMORY_LIMIT := 0x02000000

AGE_MODULE_HEAP_ADDR := 0x8C0000000
AGE_MODULE_HEAP_SIZE := 0x1C000000
AGE_MODULE_HEAP_MIN_ADDR := 0x800000000
AGE_MODULE_HEAP_MAX_ADDR := 0x900000000

PLATFORM_LAYOUT_ARGS := --runtime-dtb dist/tb323fu/running.dtb
