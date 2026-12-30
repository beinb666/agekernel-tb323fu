ENTRY(age_xox_entry)

SECTIONS
{
    . = 0;
    .text : ALIGN(16) {
        KEEP(*(.text.entry))
        *(.text .text.*)
    }
    .rodata : ALIGN(8) {
        *(.rodata .rodata.*)
    }
    .data : ALIGN(8) {
        *(.data .data.*)
    }
    .bss (NOLOAD) : ALIGN(8) {
        *(.bss .bss.* COMMON)
    }
    /DISCARD/ : {
        *(.comment .note.* .eh_frame*)
    }
}

ASSERT(ADDR(.text) == 0, "XOX text section must start at offset zero")
