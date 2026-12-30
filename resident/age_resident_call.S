#include "age/exception.h"

.section .text.resident_call, "ax"
.global age_resident_module_call
.type age_resident_module_call, %function
.align 4

#define AGE_EXECUTION_STACK_TOP_OFFSET 32
#define AGE_EXECUTION_RECOVERY_SP_OFFSET 40
#define AGE_EXECUTION_RECOVERY_PC_OFFSET 48
age_resident_module_call:
    sub sp, sp, #AGE_MODULE_CALL_FRAME_SIZE
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    mrs x9, daif
    str x9, [sp, #96]

    mov x9, sp
    str x9, [x0, #AGE_EXECUTION_RECOVERY_SP_OFFSET]
    adr x9, .Lage_module_fault_return
    str x9, [x0, #AGE_EXECUTION_RECOVERY_PC_OFFSET]
    ldr x9, [x0, #AGE_EXECUTION_STACK_TOP_OFFSET]
    mov sp, x9
    mov x9, x1
    mov x10, x2
    ldp x0, x1, [x10, #0]
    ldp x2, x3, [x10, #16]
    ldp x4, x5, [x10, #32]
    ldp x6, x7, [x10, #48]
    msr daifclr, #2
    isb
    blr x9
    msr daifset, #2
    isb

    adrp x9, age_resident_current_execution
    add x9, x9, :lo12:age_resident_current_execution
    ldr x9, [x9]
    cbz x9, .Lage_module_context_lost
    ldr x9, [x9, #AGE_EXECUTION_RECOVERY_SP_OFFSET]
    mov sp, x9
    b .Lage_module_restore

.Lage_module_fault_return:
    msr daifset, #2
    isb
    adrp x9, age_resident_current_execution
    add x9, x9, :lo12:age_resident_current_execution
    ldr x9, [x9]
    cbz x9, .Lage_module_context_lost
    ldrsw x0, [x9, #AGE_EXECUTION_RESULT_OFFSET]
    b .Lage_module_restore

.Lage_module_context_lost:
    mov x0, #-15
1:
    wfe
    b 1b

.Lage_module_restore:
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldr x9, [sp, #96]
    add sp, sp, #AGE_MODULE_CALL_FRAME_SIZE
    msr daif, x9
    isb
    ret
.size age_resident_module_call, . - age_resident_module_call
