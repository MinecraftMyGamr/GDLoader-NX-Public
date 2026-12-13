    .text
    .align 4

    /* Called through a PLT/GOT slot that could not be resolved.
       x16 holds the GOT slot address (AArch64 PLT convention). */
    .global unresolved_stub
    .type unresolved_stub, %function
unresolved_stub:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x0, x16
    mov x1, x30
    bl unresolved_called
    mov x0, #0
    ldp x29, x30, [sp], #16
    ret

    /* bionic setjmp family -> newlib (bionic jmp_buf is larger, so it fits) */
    .global b_setjmp
    .type b_setjmp, %function
b_setjmp:
    b setjmp

    .global b_sigsetjmp
    .type b_sigsetjmp, %function
b_sigsetjmp:
    b setjmp

    .global b_longjmp
    .type b_longjmp, %function
b_longjmp:
    b longjmp

    .global b_siglongjmp
    .type b_siglongjmp, %function
b_siglongjmp:
    b longjmp

    /* xmem_resume(ThreadExceptionDump *ctx, uintptr_t slot): restore the faulting thread's full
       context and continue at `slot`, which does `ldp x16, x17, [sp], #16; b <faulting pc>`.
       ThreadExceptionDump layout: x0..x28 @16, fp @248, lr @256, sp @264, pc @272, q0..q31 @288, pstate @800. */
    .global xmem_resume
    .type xmem_resume, %function
xmem_resume:
    ldr x2, [x0, #264]
    sub x2, x2, #16
    ldr x3, [x0, #144]
    ldr x4, [x0, #152]
    stp x3, x4, [x2]
    ldr w3, [x0, #800]
    and x3, x3, #0xf0000000
    msr nzcv, x3
    add x3, x0, #288
    ldp q0, q1, [x3], #32
    ldp q2, q3, [x3], #32
    ldp q4, q5, [x3], #32
    ldp q6, q7, [x3], #32
    ldp q8, q9, [x3], #32
    ldp q10, q11, [x3], #32
    ldp q12, q13, [x3], #32
    ldp q14, q15, [x3], #32
    ldp q16, q17, [x3], #32
    ldp q18, q19, [x3], #32
    ldp q20, q21, [x3], #32
    ldp q22, q23, [x3], #32
    ldp q24, q25, [x3], #32
    ldp q26, q27, [x3], #32
    ldp q28, q29, [x3], #32
    ldp q30, q31, [x3]
    mov sp, x2
    mov x16, x1
    ldp x29, x30, [x0, #248]
    ldr x28, [x0, #240]
    ldp x26, x27, [x0, #224]
    ldp x24, x25, [x0, #208]
    ldp x22, x23, [x0, #192]
    ldp x20, x21, [x0, #176]
    ldp x18, x19, [x0, #160]
    ldp x14, x15, [x0, #128]
    ldp x12, x13, [x0, #112]
    ldp x10, x11, [x0, #96]
    ldp x8, x9, [x0, #80]
    ldp x6, x7, [x0, #64]
    ldp x4, x5, [x0, #48]
    ldp x2, x3, [x0, #32]
    ldp x0, x1, [x0, #16]
    br x16
