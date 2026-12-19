/*
 * Interpreter entry for ppc32 (32-bit PowerPC, big endian, SysV ABI).
 *
 * r1 still holds the kernel-built startup frame (argc/argv/envp/auxv); keep
 * it, run the linker on a fresh 16-byte aligned frame, then restore it before
 * entering the payload so its _start finds the frame where the ABI expects
 * it.  The interpreter is a shared object, but clang's ppc32 PIC code builds
 * r30 (the GOT base) from .got2 in every function prologue, so the entry stub
 * itself needs no TOC setup.
 *
 * r13 is the Astia thread pointer (TCB base, Variant I) and r2 is the
 * compiler TLS base derived from it (r13 + 0x7010 = TLS image + 0x7000).
 * Both belong to the payload: this stub never writes them, and the kernel
 * preserves them across sc and sigreturn.
 */
    .text
    .globl ld_start
    .hidden ld_main
    .type ld_start, @function
ld_start:
    mflr    0
    stwu    1, -32(1)
    stw     0, 36(1)
    stw     31, 24(1)
    addi    3, 1, 32          /* original r1: the startup frame */
    bl      ld_main
    lwz     0, 36(1)
    mtlr    0
    lwz     31, 24(1)
    addi    1, 1, 32
    /* ld_main returns uint64_t: the ppc32 ABI returns it in r3:r4 with the
       high word in r3, so the payload entry is the low word in r4. */
    mtctr   4
    bctr
    .size ld_start, .-ld_start

/*
 * Raw trap for the loader's own syscalls.  The C ABI passes the number in r3
 * and a0-a5 in r4-r9; the kernel ABI wants the number in r0 and the arguments
 * in r3-r8, and returns the result in r3 (negative errno on failure, with no
 * CR0.SO flag).  The moves run from the lowest destination upward so no
 * source is overwritten before it is read.  The loader cannot depend on the
 * libc it loads, so it carries its own copy of the shim.
 */
    .globl __astia_raw6
    .hidden __astia_raw6
    .type __astia_raw6, @function
__astia_raw6:
    mr      0, 3
    mr      3, 4
    mr      4, 5
    mr      5, 6
    mr      6, 7
    mr      7, 8
    mr      8, 9
    sc
    blr
    .size __astia_raw6, .-__astia_raw6

    .section .note.GNU-stack,"",@progbits
