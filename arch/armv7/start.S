/*
 * Interpreter entry for ARMv7-A.  The kernel hands over the startup frame in
 * %sp; keep it, run the linker on an 8-byte aligned stack, then restore it
 * before entering the payload so argc/argv/auxv are where its _start expects
 * them.
 */
    .text
    .arm
    .globl ld_start
    .hidden ld_main
    .type ld_start, %function
ld_start:
    mov     r4, sp
    bic     sp, sp, #7
    mov     r0, r4
    bl      ld_main
    mov     sp, r4
    bx      r0
    .size ld_start, .-ld_start

/*
 * Raw trap for the loader's own syscalls.  ARM EABI passes the number and the
 * first three arguments in r0-r3 and the rest on the stack; the kernel reads
 * r7 = number, r0-r5 = a0-a5 and returns the result in r0 (negative errno on
 * failure).  The loader cannot depend on the libc it loads, so it carries its
 * own copy of the shim.
 */
    .globl __astia_raw6
    .hidden __astia_raw6
    .type __astia_raw6, %function
__astia_raw6:
    push    {r4, r5, lr}
    mov     r7, r0
    mov     r0, r1
    mov     r1, r2
    mov     r2, r3
    ldr     r3, [sp, #12]
    ldr     r4, [sp, #16]
    ldr     r5, [sp, #20]
    svc     0
    pop     {r4, r5, pc}
    .size __astia_raw6, .-__astia_raw6

    .section .note.GNU-stack,"",%progbits
