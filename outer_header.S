.section .text.boot, "ax"
.global _start
_start:
    // ARM64 Image header (64 bytes)
    .word 0x14000010
    .word 0xD503201F
    .quad 0
    .quad 0
    .quad 0
    .quad 0
    .quad 0
    .quad 0
    .word 0x644D5241
    .word 0
    .balign 64

    // Do not depend on the transient ABL stack after kernel handoff.
    adrp x9, age_boot_stack_top_value
    ldr  x9, [x9, :lo12:age_boot_stack_top_value]
    mov  sp, x9

    // 保存 ABL 传来的 DTB (x0)
    adrp x10, dtb_addr
    add  x10, x10, :lo12:dtb_addr
    str  x0, [x10]

    // 跳转到外层壳主代码
    adrp x0, outer_main
    add  x0, x0, :lo12:outer_main
    br   x0

.section .data
.global dtb_addr
.align 8
dtb_addr:
    .quad 0
