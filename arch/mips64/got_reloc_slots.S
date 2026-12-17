/*
 * Spare REL32 entries for the GOT bootstrap.
 *
 * MIPS linkers fill GOT slots for local symbols with link-time values and
 * emit no dynamic relocations for them, so the interpreter must relocate its
 * own GOT before entering ld_main.  Each slot below is an absolute pointer to
 * itself in .data.rel.ro, which the linker turns into an R_MIPS_REL32 entry
 * in .rel.dyn; patch_got.py rewrites those entries to target the GOT slots
 * that hold defined symbol addresses, and start.S applies DT_REL at startup.
 *
 * The slots are never read: only their relocation entries matter.
 */
    .section .data.rel.ro,"aw",@progbits
    .balign 8
    .globl __mips64_got_reloc_slots
__mips64_got_reloc_slots:
    .rept 64
    .quad __mips64_got_reloc_slots
    .endr
    .size __mips64_got_reloc_slots, . - __mips64_got_reloc_slots
