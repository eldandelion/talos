    .syntax unified
    .arch armv7-a
    .text
    .align 2

    .global abi___aeabi_ldivmod
    .hidden abi___aeabi_ldivmod
    .type abi___aeabi_ldivmod, %function
abi___aeabi_ldivmod:
    push    {r4, lr}
    sub     sp, sp, #16
    add     r4, sp, #8
    str     r4, [sp, #0]
    bl      abi_ldivmod_c
    ldr     r2, [sp, #8]
    ldr     r3, [sp, #12]
    add     sp, sp, #16
    pop     {r4, pc}
    .size abi___aeabi_ldivmod, .-abi___aeabi_ldivmod
