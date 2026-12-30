# Lenovo Legion Tab Y700 Gen 4 (TB322FC / SM8750 / sun, 12 GiB RAM)
# Verified against stock/port ABL (entry=0x9fa00000, LOAD=0x9fa00000+0x39000),
# XBL memorymap (Kernel 0xA8000000..0xB8000000), live /sys/firmware/fdt, and
# /proc/iomem on GKI 6.6.118-android15-8.
KERNEL_IMAGE ?= dist/tb322fc/kernel
KERNEL_BASE_ADDR := 0xA8000000
KERNEL_REGION_SIZE := 0x10000000
MAX_KERNEL_SIZE := 0x04000000

AGE_LOAD_ADDR := 0xAC000000
AGE_STAGE_SIZE := 0x03E00000
AGE_RESIDENT_LIMIT := 0xAD780000
AGE_INNER_LIMIT := 0xAEF80000

# Pool geometry inside the 62 MiB window (0xAC000000..0xAFE00000).
# Leaves clearance before the 8 KiB firmware reserve at 0xAFFFE000 and the
# runtime initrd at 0xB756A000..0xB7FFF4CC; runtime DTB (~865 KiB) fits inside
# the 2 MiB DTB slot at 0xAFC00000 and IPC stays at 0xAF000000 (12 MiB).
AGE_DTB_CAPACITY := 0x00200000
AGE_IPC_SIZE := 0x00C00000
AGE_PERSIST_SIZE := 0x00080000
AGE_XOX_POOL_SIZE := 0x01800000
AGE_MODULE_MEMORY_LIMIT := 0x02000000

# 448 MiB inside the high System RAM bank (0x8C0000000..0x980000000 is free of
# reservations, followed by 0x980000000..0xB00000000; L1 translation slot 35).
AGE_MODULE_HEAP_ADDR := 0x8C0000000
AGE_MODULE_HEAP_SIZE := 0x1C000000
AGE_MODULE_HEAP_MIN_ADDR := 0x800000000
AGE_MODULE_HEAP_MAX_ADDR := 0x900000000

PLATFORM_LAYOUT_ARGS := --runtime-dtb dist/tb322fc/running.dtb
