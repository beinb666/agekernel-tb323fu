#include "age/exception.h"

.section .text.resident_vectors, "ax"
.global age_resident_vectors
.align 11

.macro AGE_VECTOR vector_id
    msr spsel, #0
    sub sp, sp, #AGE_EXCEPTION_FRAME_SIZE
    str x16, [sp, #(16 * 8)]
    mov x16, #\vector_id
    b age_resident_exception_entry
    .space 108
.endm

age_resident_vectors:
    AGE_VECTOR 0
    AGE_VECTOR 1
    AGE_VECTOR 2
    AGE_VECTOR 3
    AGE_VECTOR 4
    AGE_VECTOR 5
    AGE_VECTOR 6
    AGE_VECTOR 7
    AGE_VECTOR 8
    AGE_VECTOR 9
    AGE_VECTOR 10
    AGE_VECTOR 11
    AGE_VECTOR 12
    AGE_VECTOR 13
    AGE_VECTOR 14
    AGE_VECTOR 15

.type age_resident_exception_entry, %function
age_resident_exception_entry:
    msr daifset, #0xf
    stp x0, x1, [sp, #(0 * 8)]
    stp x2, x3, [sp, #(2 * 8)]
    stp x4, x5, [sp, #(4 * 8)]
    stp x6, x7, [sp, #(6 * 8)]
    stp x8, x9, [sp, #(8 * 8)]
    stp x10, x11, [sp, #(10 * 8)]
    stp x12, x13, [sp, #(12 * 8)]
    stp x14, x15, [sp, #(14 * 8)]
    stp x17, x18, [sp, #(17 * 8)]
    stp x19, x20, [sp, #(19 * 8)]
    stp x21, x22, [sp, #(21 * 8)]
    stp x23, x24, [sp, #(23 * 8)]
    stp x25, x26, [sp, #(25 * 8)]
    stp x27, x28, [sp, #(27 * 8)]
    stp x29, x30, [sp, #(29 * 8)]
    mrs x0, sp_el1
    str x0, [sp, #AGE_EXCEPTION_SP_OFFSET]
    mrs x0, elr_el1
    str x0, [sp, #AGE_EXCEPTION_ELR_OFFSET]
    mrs x0, spsr_el1
    str x0, [sp, #AGE_EXCEPTION_SPSR_OFFSET]
    mrs x0, esr_el1
    str x0, [sp, #AGE_EXCEPTION_ESR_OFFSET]
    mrs x0, far_el1
    str x0, [sp, #AGE_EXCEPTION_FAR_OFFSET]
    str x16, [sp, #AGE_EXCEPTION_VECTOR_OFFSET]
    str xzr, [sp, #(AGE_EXCEPTION_VECTOR_OFFSET + 8)]
    mov x0, sp
    bl age_resident_exception

    ldr x16, [sp, #AGE_EXCEPTION_SP_OFFSET]
    msr sp_el1, x16
    ldr x16, [sp, #AGE_EXCEPTION_ELR_OFFSET]
    msr elr_el1, x16
    ldr x16, [sp, #AGE_EXCEPTION_SPSR_OFFSET]
    msr spsr_el1, x16
    ldp x0, x1, [sp, #(0 * 8)]
    ldp x2, x3, [sp, #(2 * 8)]
    ldp x4, x5, [sp, #(4 * 8)]
    ldp x6, x7, [sp, #(6 * 8)]
    ldp x8, x9, [sp, #(8 * 8)]
    ldp x10, x11, [sp, #(10 * 8)]
    ldp x12, x13, [sp, #(12 * 8)]
    ldp x14, x15, [sp, #(14 * 8)]
    ldp x17, x18, [sp, #(17 * 8)]
    ldp x19, x20, [sp, #(19 * 8)]
    ldp x21, x22, [sp, #(21 * 8)]
    ldp x23, x24, [sp, #(23 * 8)]
    ldp x25, x26, [sp, #(25 * 8)]
    ldp x27, x28, [sp, #(27 * 8)]
    ldp x29, x30, [sp, #(29 * 8)]
    ldr x16, [sp, #(16 * 8)]
    add sp, sp, #AGE_EXCEPTION_FRAME_SIZE
    msr spsel, #1
    eret
.size age_resident_exception_entry, . - age_resident_exception_entry
