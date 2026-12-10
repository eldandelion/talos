    .syntax unified
    .arch armv7-a
    .fpu vfpv3-d16
    .text
    .align 2

/* Bionic 256-byte jmp_buf layout (64 x 32-bit words, offsets <= 255):
 *   [0..39]   : r4, r5, r6, r7, r8, r9, r10, r11, sp, lr (10 regs = 40B)
 *   [40..47]  : padding for 8B alignment
 *   [48..111] : d8..d15 (8 x 64-bit VFP callee-saved regs = 64B)
 *   [112..115]: fpscr (4B)
 *   [116..119]: savesigs flag (4B)
 *   [120..123]: saved bionic_sigset_t (4B)
 */

    .global abi_setjmp
    .hidden abi_setjmp
    .type abi_setjmp, %function
abi_setjmp:
    /* Bionic setjmp() saves/restores signal mask (unlike _setjmp). */
    mov     r1, #1
    b       abi_sigsetjmp
    .size abi_setjmp, .-abi_setjmp

    .global abi__setjmp
    .hidden abi__setjmp
    .type abi__setjmp, %function
abi__setjmp:
    mov     r1, #0
    b       abi_sigsetjmp
    .size abi__setjmp, .-abi__setjmp

    .global abi_sigsetjmp
    .hidden abi_sigsetjmp
    .type abi_sigsetjmp, %function
abi_sigsetjmp:
    /* r0 = bionic_jmp_buf, r1 = savesigs */
    mov     r12, sp
    stmia   r0, {r4-r11, r12, lr}
    add     r2, r0, #48
    vstmia  r2, {d8-d15}
    vmrs    r2, fpscr
    str     r2, [r0, #112]
    str     r1, [r0, #116]
    cmp     r1, #0
    beq     1f
    push    {r0, lr}
    mov     r0, #2              /* SIG_SETMASK (ignored when set == NULL) */
    mov     r1, #0
    ldr     r2, [sp, #0]
    add     r2, r2, #120
    bl      abi_pthread_sigmask
    pop     {r0, lr}
1:
    mov     r0, #0
    bx      lr
    .size abi_sigsetjmp, .-abi_sigsetjmp

    .global abi_longjmp
    .hidden abi_longjmp
    .type abi_longjmp, %function
abi_longjmp:
    b       abi_siglongjmp
    .size abi_longjmp, .-abi_longjmp

    .global abi_siglongjmp
    .hidden abi_siglongjmp
    .type abi_siglongjmp, %function
abi_siglongjmp:
    /* r0 = bionic_jmp_buf, r1 = val */
    cmp     r1, #0
    moveq   r1, #1
    ldr     r2, [r0, #116]
    cmp     r2, #0
    beq     2f
    push    {r0, r1}
    mov     r0, #2              /* SIG_SETMASK */
    ldr     r1, [sp, #0]
    add     r1, r1, #120
    mov     r2, #0
    bl      abi_pthread_sigmask
    pop     {r0, r1}
2:
    ldr     r2, [r0, #112]
    vmsr    fpscr, r2
    add     r2, r0, #48
    vldmia  r2, {d8-d15}
    ldmia   r0, {r4-r11, r12, lr}
    mov     sp, r12
    mov     r0, r1
    bx      lr
    .size abi_siglongjmp, .-abi_siglongjmp
