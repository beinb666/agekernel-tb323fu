.section .text.resident_entry, "ax"
.global age_resident_secondary_entry
.type age_resident_secondary_entry, %function
.align 6

age_resident_secondary_entry:
    msr daifset, #0xf
    mov x19, x0
    mrs x9, CurrentEL
    cmp x9, #0x8
    b.eq .Lresident_drop_el2
    cmp x9, #0x4
    b.eq .Lresident_el1
    b .Lresident_halt

.Lresident_drop_el2:
    cmp x19, #2
    b.eq .Lresident_halt
    mrs x9, ICC_SRE_EL2
    mov x10, #9
    orr x9, x9, x10
    msr ICC_SRE_EL2, x9
    isb
    mrs x9, ICC_SRE_EL2
    and x9, x9, x10
    cmp x9, #9
    b.ne .Lresident_halt
    mov x9, #(1 << 31)
    msr hcr_el2, x9
    mrs x9, cptr_el2
    bic x9, x9, #(1 << 10)
    msr cptr_el2, x9
    mov x9, #3
    msr cnthctl_el2, x9
    msr cntvoff_el2, xzr
    adrp x9, age_resident_stack_end
    add x9, x9, :lo12:age_resident_stack_end
    msr sp_el1, x9
    adr x9, .Lresident_el1
    msr elr_el2, x9
    mov x9, #0x3c5
    msr spsr_el2, x9
    isb
    eret

.Lresident_el1:
    msr spsel, #1
    mrs x9, cpacr_el1
    orr x9, x9, #(3 << 20)
    msr cpacr_el1, x9
    adrp x9, age_resident_stack_end
    add x9, x9, :lo12:age_resident_stack_end
    mov sp, x9
    adrp x9, age_resident_exception_stack_end
    add x9, x9, :lo12:age_resident_exception_stack_end
    msr sp_el0, x9
    adrp x9, age_resident_vectors
    add x9, x9, :lo12:age_resident_vectors
    msr vbar_el1, x9
    isb
    bl age_mmu_enable
    cbnz w0, .Lresident_halt
    mrs x0, mpidr_el1
    mov x1, x19
    bl age_resident_run

.Lresident_halt:
    wfe
    b .Lresident_halt

.size age_resident_secondary_entry, . - age_resident_secondary_entry

.section .bss.resident_stack, "aw", %nobits
.balign 4096
.global age_resident_stack_start
age_resident_stack_start:
    .skip 65536
.global age_resident_stack_end
age_resident_stack_end:

.section .bss.resident_exception_stack, "aw", %nobits
.balign 4096
.global age_resident_exception_stack_start
age_resident_exception_stack_start:
    .skip 65536
.global age_resident_exception_stack_end
age_resident_exception_stack_end:
