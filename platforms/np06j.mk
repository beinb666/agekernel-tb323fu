# RedMagicOS 11.5.18 NP06J (White Fox edition 5) on Lenovo Y700 Gen 5 hardware
# (TB323FU / SM8850P CanoeP, 12 GiB + 256 GiB, 4 KiB pages).
#
# Boot image evidence:
#   - boot_a.img: Android boot v4, 100,663,296 bytes, kernel 39,954,944 bytes,
#     ramdisk 0, kernel banner 6.12.30-android16-5-g1750f757fabe-ab13938768-4k.
#   - vendor_boot_a.img: 18 concatenated DTBs; live ro.boot.dtb_idx=12 selects
#     CanoeP v2 SoC, qcom,msm-id 0x295 revision 2, compatible qcom,canoep.
#   - live ro.boot.hwboardid=SM8850P_12+256_11, ro.soc.model=SM8850P,
#     ro.boot.dtbo_idx=47, MemTotal=11508664 kB.
#   - Also save the boot-selected vendor base DTB as vendor_base_idx12.dtb.
#   - Y700 Gen 5 12 GiB hardware memory geometry (runtime DTB from the same
#     TB323FU board; used because this RedMagicOS build is unrooted and live
#     /sys/firmware/fdt is not readable over ADB):
#       Kernel code 0xc7800000.. -> kernel window 0xc7800000+0x10000000
#       AGE window 0xcb800000..0xcf600000, clear of kernel and reservations
#       High System RAM starts at 0x8c0000000; 448 MiB module heap fits below
#       0xa0000000 and the 0x900000000 module-heap limit.
# The CanoeP vendor DTB lists no no-map reservation inside 0xcb800000..0xcf600000.
KERNEL_IMAGE ?= dist/np06j/kernel
KERNEL_BASE_ADDR := 0xC7800000
KERNEL_REGION_SIZE := 0x10000000
MAX_KERNEL_SIZE := 0x04000000

AGE_LOAD_ADDR := 0xCB800000
AGE_STAGE_SIZE := 0x03E00000
AGE_RESIDENT_LIMIT := 0xCCF80000
AGE_INNER_LIMIT := 0xCE780000

AGE_DTB_CAPACITY := 0x00200000
AGE_IPC_SIZE := 0x00C00000
AGE_PERSIST_SIZE := 0x00080000
AGE_XOX_POOL_SIZE := 0x01800000
AGE_MODULE_MEMORY_LIMIT := 0x02000000

AGE_MODULE_HEAP_ADDR := 0x8C0000000
AGE_MODULE_HEAP_SIZE := 0x1C000000
AGE_MODULE_HEAP_MIN_ADDR := 0x800000000
AGE_MODULE_HEAP_MAX_ADDR := 0x900000000

PLATFORM_LAYOUT_ARGS := --runtime-dtb dist/np06j/running.dtb
