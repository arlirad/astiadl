/*
 * Lazy PLT entry.  Astia links its DSOs with -z now and the interpreter binds
 * every JUMP_SLOT eagerly, so this entry is never taken; it exists because
 * the shared C code publishes its address in GOT[2].  A hit is an interpreter
 * bug and traps instead of branching into unmapped memory.
 */
    .syntax unified
    .arm
    .text
    .globl ld_lazy_resolve_entry
    .hidden ld_lazy_resolve_entry
    .type ld_lazy_resolve_entry, %function
ld_lazy_resolve_entry:
    udf     #0
1:  b       1b
    .size ld_lazy_resolve_entry, .-ld_lazy_resolve_entry

    .section .note.GNU-stack,"",%progbits
