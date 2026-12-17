/*
 * Lazy PLT entry.  Astia links its DSOs with -z now and the interpreter binds
 * every JUMP_SLOT eagerly, so this entry is never taken; it exists because
 * the shared C code publishes its address in GOT[2].  A hit is an interpreter
 * bug, so spin instead of branching into unmapped memory.
 */
    .text
    .set noreorder
    .globl ld_lazy_resolve_entry
    .hidden ld_lazy_resolve_entry
    .ent ld_lazy_resolve_entry
ld_lazy_resolve_entry:
1:  b 1b
     nop
    .end ld_lazy_resolve_entry

    .section .note.GNU-stack,"",@progbits
