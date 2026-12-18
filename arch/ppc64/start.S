/*
 * Interpreter entry for ppc64 (ELFv2, big endian).
 *
 * r1 still holds the kernel-built startup frame.  The interpreter is a
 * shared object entered at its global entry point (r12 = entry), so the
 * standard prologue establishes r2 (TOC) before any C code runs.  ld_main
 * returns the payload entry address; r12 is set to it so the payload's own
 * global entry can derive its TOC, and the untouched startup frame is
 * restored before branching.
 */
    .abiversion 2
    .text
    .globl ld_start
    .hidden ld_main
    .type ld_start, @function
ld_start:
.Lld_gep:
    addis 2, 12, .TOC.-.Lld_gep@ha
    addi 2, 2, .TOC.-.Lld_gep@l
.Lld_lep:
    .localentry ld_start, .Lld_lep-.Lld_gep

    mr 31, 1
    mr 3, 1
    bl ld_main
    nop
    mr 1, 31
    mr 12, 3
    mtctr 3
    bctr
    .size ld_start, .-ld_start
