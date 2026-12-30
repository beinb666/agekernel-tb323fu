OUTPUT_FORMAT("elf64-littleaarch64")
ENTRY(_start)
AGE_KERNEL_BASE = DEFINED(AGE_LINK_KERNEL_BASE) ? AGE_LINK_KERNEL_BASE : 0xA8000000;
SECTIONS {
    . = AGE_KERNEL_BASE;
    _start = .;
    .text.boot : { KEEP(*(.text.boot)) }
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
    _end = .;
    /* fixed outer shell size = 16KB */
    . = AGE_KERNEL_BASE + 0x4000;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
