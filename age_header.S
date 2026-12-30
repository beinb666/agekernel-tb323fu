// age_header.S - ARM64 Linux 内核头伪装
// 目的：让 ABL/TrustZone 认为这是一个合法的 Linux 内核镜像
//
// 标准 ARM64 Image 头格式（64 字节）：
//   code0/code1: 可执行指令
//   text_offset: 内核 text 段相对加载地址的偏移（标准 0x80000）
//   image_size:  镜像有效大小
//   magic:       "ARM\x64" = 0x644D5241

.section .text.boot, "ax"
.global arm64_header_trampoline
.type arm64_header_trampoline, %function
.align 6

arm64_header_trampoline:
    // === ARM64 Linux Image Header (64 bytes) ===
    // code0: b . + 0x40  (跳转到 64 字节后的跳板代码)
    .word 0x14000010

    // code1: nop
    .word 0xD503201F

    // text_offset = 0
    .quad 0x00000000

    // image_size = 0（由 boot.img 头决定，ABL 不读此字段）
    .quad 0x00000000

    // flags = 0
    .quad 0x00000000

    // res2 - res4 = 0
    .quad 0x00000000
    .quad 0x00000000
    .quad 0x00000000

    // magic = "ARM\x64"
    .word 0x644D5241

    // res5 = 0
    .word 0x00000000

    // 确保整个头正好是 64 字节
    .balign 64

    // === 跳板代码 ===
    // ABL 跳转时 x0 = DTB 地址，先保存
    adrp x11, dtb_addr_from_abl
    add  x11, x11, #:lo12:dtb_addr_from_abl
    str  x0, [x11]

    // 跳转到 age_main
    adr  x0, age_main
    br   x0

.size arm64_header_trampoline, . - arm64_header_trampoline

.section .data.boot, "aw"
// ABL 传递的 DTB 地址（x0 寄存器）
.global dtb_addr_from_abl
.balign 8
dtb_addr_from_abl:
    .quad 0
