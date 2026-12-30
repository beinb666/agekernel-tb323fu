OUTPUT_FORMAT("elf64-littleaarch64")
ENTRY(arm64_header_trampoline)
AGE_LOAD_BASE = DEFINED(AGE_LINK_LOAD_ADDR) ? AGE_LINK_LOAD_ADDR : 0x83000000;
AGE_RESIDENT_LIMIT = DEFINED(AGE_LINK_RESIDENT_LIMIT) ? AGE_LINK_RESIDENT_LIMIT : 0x86B00000;
AGE_INNER_LIMIT = DEFINED(AGE_LINK_INNER_LIMIT) ? AGE_LINK_INNER_LIMIT : 0x88B00000;
SECTIONS {
    . = AGE_LOAD_BASE;
    _start = .;
    age_runtime_text_start = .;
    .text.boot : { KEEP(*(.text.boot)) }
    .text : { *(.text*) }
    . = ALIGN(4096);
    age_runtime_text_end = .;
    age_runtime_rodata_start = .;
    .rodata : { *(.rodata*) }
    . = ALIGN(4096);
    age_runtime_rodata_end = .;
    age_runtime_data_start = .;
    .data : { *(.data*) KEEP(*(.data.boot)) }
    .bss : {
        _bss_start = .;
        *(.bss*) *(COMMON)
        _bss_end = .;
    }
    . = ALIGN(4096);
    age_runtime_data_end = .;
    age_runtime_end = .;
    .kernel_payload : { *(.kernel.payload) }
    _end = .;
    ASSERT(age_runtime_end <= AGE_RESIDENT_LIMIT,
           "Arrogance resident runtime overlaps the XOX page pool")
    ASSERT(_end <= AGE_INNER_LIMIT,
           "Arrogance inner image overlaps persistent/IPC memory")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
