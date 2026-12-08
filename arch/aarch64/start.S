/*
 * Interpreter entry.  SP still holds the kernel-built startup frame; keep it,
 * run the linker on the same 16-byte aligned stack, then restore it before
 * entering the payload so argc/argv/auxv are where its _start expects them.
 */
    .globl ld_start
    .hidden ld_main
ld_start:
    adrp x9, ld_saved_stack
    add  x9, x9, :lo12:ld_saved_stack
    mov  x10, sp
    str  x10, [x9]

    mov  x0, sp
    bl   ld_main

    adrp x9, ld_saved_stack
    add  x9, x9, :lo12:ld_saved_stack
    ldr  x10, [x9]
    mov  sp, x10
    br   x0

    .section .bss
    .align 3
ld_saved_stack:
    .quad 0
