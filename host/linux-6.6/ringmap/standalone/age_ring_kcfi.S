/*
 * KCFI-prefixed entry wrappers and required ARM64 module PLT stub sections
 * for Android 15 GKI 6.6 kernels with CONFIG_CFI_CLANG + CONFIG_ARM64_MODULE_PLTS.
 */
#ifdef HAVE_KCFI_INC
#include "kcfi_hashes.inc"
#else
.equ GKI_KCFI_INIT,    0x36b1c5a6
.equ GKI_KCFI_EXIT,    0xa540670c
.equ GKI_KCFI_OPEN,    0x8f07ca55
.equ GKI_KCFI_MMAP,    0x859ac804
#endif

.section .plt, "ax", %progbits
.balign 16
.byte 0

.section .init.plt, "ax", %progbits
.byte 0

.section .text.ftrace_trampoline, "ax", %progbits
.byte 0

.section .init.text, "ax", %progbits
.balign 4
.word GKI_KCFI_INIT
.global init_module
.type init_module, %function
init_module:
    b age_ring_init_impl
.size init_module, . - init_module

.section .exit.text, "ax", %progbits
.balign 4
.word GKI_KCFI_EXIT
.global cleanup_module
.type cleanup_module, %function
cleanup_module:
    b age_ring_exit_impl
.size cleanup_module, . - cleanup_module

.section .text, "ax", %progbits
.balign 4
.word GKI_KCFI_OPEN
.global age_ring_open_kcfi
.type age_ring_open_kcfi, %function
age_ring_open_kcfi:
    b age_ring_open_impl
.size age_ring_open_kcfi, . - age_ring_open_kcfi

.balign 4
.word GKI_KCFI_OPEN
.global age_ring_release_kcfi
.type age_ring_release_kcfi, %function
age_ring_release_kcfi:
    b age_ring_release_impl
.size age_ring_release_kcfi, . - age_ring_release_kcfi

.balign 4
.word GKI_KCFI_MMAP
.global age_ring_mmap_kcfi
.type age_ring_mmap_kcfi, %function
age_ring_mmap_kcfi:
    b age_ring_mmap_impl
.size age_ring_mmap_kcfi, . - age_ring_mmap_kcfi
