/*
 * Interpreter entry for SPARC V8.
 *
 * %sp still holds the kernel-built startup frame; keep it, run the linker in
 * a fresh register window, then restore the window before entering the
 * payload so argc/argv/auxv are where its _start expects them.
 */
    .text
    .globl ld_start
    .hidden ld_main
    .type ld_start, @function
ld_start:
    mov     %sp, %o0
    save    %sp, -96, %sp
    mov     %i0, %o0
    call    ld_main
     nop
    mov     %o0, %i0
    restore
    jmp     %o0
     nop
    .size ld_start, .-ld_start

/*
 * Raw trap for the loader's own syscalls.  SPARC V8 keeps the number in %g1,
 * the arguments in %o0-%o5, and returns the result in %o0 (negative errno on
 * failure).  The C ABI passes the number plus five arguments in %o0-%o5 and
 * the seventh argument at [%sp+92], so shift everything into place first.
 * The loader cannot depend on the libc it loads, so it carries its own copy
 * of the shim.
 */
    .globl __astia_raw6
    .hidden __astia_raw6
    .type __astia_raw6, @function
__astia_raw6:
    mov     %o0, %g1
    mov     %o1, %o0
    mov     %o2, %o1
    mov     %o3, %o2
    mov     %o4, %o3
    mov     %o5, %o4
    ld      [%sp+92], %o5
    ta      0x10
    jmp     %o7+8
     nop
    .size __astia_raw6, .-__astia_raw6

    .section .note.GNU-stack,"",@progbits
