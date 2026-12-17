/*
 * Interpreter entry for ARMv7 (EABI).  The kernel hands over the startup
 * frame in sp (argc/argv/envp/auxv); keep it, run the linker on an 8-byte
 * aligned stack, then restore it before entering the payload so its _start
 * finds the frame where EABI expects it.
 */
    .syntax unified
    .arm
    .text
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
 * Raw trap for the loader's own syscalls: svc #0 with the number in r7 and
 * the arguments in r0-r5 (a0-a5).  The C ABI passes number, a0-a2 in
 * r0-r3 and a3-a5 on the stack; the shim moves them into place.  r4, r5
 * and r7 are callee-saved in AAPCS, so they are restored afterwards even
 * though the Astia ARMv7 kernel preserves r0-r12 across SVC.
 */
    .globl __astia_raw6
    .hidden __astia_raw6
    .type __astia_raw6, %function
__astia_raw6:
    push    {r4, r5, r7, lr}
    mov     r7, r0
    mov     r0, r1
    mov     r1, r2
    mov     r2, r3
    ldr     r3, [sp, #16]
    ldr     r4, [sp, #20]
    ldr     r5, [sp, #24]
    svc     #0
    pop     {r4, r5, r7, lr}
    bx      lr
    .size __astia_raw6, .-__astia_raw6

/*
 * ARM EABI memory helpers: clang lowers struct copies and zero-init to
 * __aeabi_mem* even with -fno-builtin.  These are plain byte loops so they
 * never recurse into the C memcpy/memset (which may itself be lowered into
 * calls to the word-sized variants).
 */
    .globl __aeabi_memcpy
    .hidden __aeabi_memcpy
    .globl __aeabi_memcpy4
    .hidden __aeabi_memcpy4
    .globl __aeabi_memcpy8
    .hidden __aeabi_memcpy8
__aeabi_memcpy:
__aeabi_memcpy4:
__aeabi_memcpy8:
    cmp     r2, #0
    bxeq    lr
1:  ldrb    r3, [r1], #1
    strb    r3, [r0], #1
    subs    r2, r2, #1
    bne     1b
    bx      lr

    .globl __aeabi_memset
    .hidden __aeabi_memset
    .globl __aeabi_memset4
    .hidden __aeabi_memset4
    .globl __aeabi_memset8
    .hidden __aeabi_memset8
__aeabi_memset:
__aeabi_memset4:
__aeabi_memset8:
    cmp     r1, #0
    bxeq    lr
2:  strb    r2, [r0], #1
    subs    r1, r1, #1
    bne     2b
    bx      lr

    .globl __aeabi_memclr
    .hidden __aeabi_memclr
    .globl __aeabi_memclr4
    .hidden __aeabi_memclr4
    .globl __aeabi_memclr8
    .hidden __aeabi_memclr8
__aeabi_memclr:
__aeabi_memclr4:
__aeabi_memclr8:
    mov     r2, #0
    b       __aeabi_memset

    .section .note.GNU-stack,"",%progbits
