KERNEL_IMAGE ?= kernel
KERNEL_BASE_ADDR := 0xA8000000
KERNEL_REGION_SIZE := 0x10000000
MAX_KERNEL_SIZE := 0x04000000

AGE_LOAD_ADDR := 0xAC000000
AGE_STAGE_SIZE := 0x03E00000
AGE_RESIDENT_LIMIT := 0xAD780000
AGE_INNER_LIMIT := 0xAEF80000

# Pool geometry inside the 62 MiB window (0xAC000000..0xAFE00000).  That is
# the largest 2 MiB-aligned span the ABL Kernel region still offers: an 8 KiB
# firmware reserve sits at 0xAFFFE000 and the initrd starts at 0xB6BBC000.
# DTB_CAPACITY stays at the ARM64 2 MiB limit so AGE_DTB_ADDR keeps its 2 MiB
# alignment; the IPC window holds the 8 MiB XOX image upload buffer; the XOX
# pool holds module images; the rest between the inner image and the XOX pool
# is the resident arena.  Widening the window costs nothing in image size --
# only the AGE bundle at its front is written to the file.
AGE_DTB_CAPACITY := 0x00200000
AGE_IPC_SIZE := 0x00C00000
AGE_PERSIST_SIZE := 0x00080000
AGE_XOX_POOL_SIZE := 0x01800000
AGE_MODULE_MEMORY_LIMIT := 0x02000000

# 448 MiB of the high System RAM bank: 0x8C0000000..0xAE94C9000 is free of
# reservations, 1 GiB aligned and lives in its own 1 GiB L1 translation slot.
AGE_MODULE_HEAP_ADDR := 0x8C0000000
AGE_MODULE_HEAP_SIZE := 0x1C000000
AGE_MODULE_HEAP_MIN_ADDR := 0x800000000
AGE_MODULE_HEAP_MAX_ADDR := 0x900000000

PLATFORM_LAYOUT_ARGS := \
	--abl images/abl_a.img --abl images/abl_b.img \
	--xbl-config images/xbl_config_a.img \
	--xbl-config images/xbl_config_b.img
