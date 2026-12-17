/*
 * Interpreter entry for MIPS64 (N64).
 *
 * %sp still holds the kernel-built startup frame; the linker runs with a
 * proper $gp and the payload gets the untouched frame back.  The interpreter
 * is a shared object, so the entry sets up $gp itself before calling into
 * PIC C code.
 */
    .text
    .set noreorder
    .globl ld_start
    .hidden ld_main
    .ent ld_start
ld_start:
    bal     1f
     nop
1:
    /*
     * $gp setup, spelled out: LLVM's assembler accepts .cpload but expands
     * it to nothing, which leaves $gp at zero and every GOT access a wild
     * load.  This is the classic _gp_disp sequence: $31 holds the address
     * of the label above, and the linker defines _gp_disp as the distance
     * from there to the GOT.
     */
    lui     $gp, %hi(_gp_disp)
    daddiu  $gp, $gp, %lo(_gp_disp)
    daddu   $gp, $gp, $31

    /*
     * TODO(mips64): $25 is the PIC anchor the compiler prologue derives the
     * GOT from, and it must hold the run-time address of ld_main.  The
     * linker fills local GOT slots in statically and emits no dynamic
     * relocations for them, so the load bias has to be known here - but no
     * supported linker accepts a link-time-constant expression for it in a
     * shared object.  Until the bootstrap relocation is settled, MIPS64
     * cannot enter ld_main.
     */
    move    $4, $sp
    jal     ld_main
     nop
    jr      $2
     nop
    .end ld_start

/*
 * Raw trap for the loader's own syscalls.  N64 keeps the number in $2, the
 * arguments in $4-$9 (a0-a3, t0, t1) and returns the result in $2 (negative
 * errno on failure).  The C ABI passes the number and the six arguments in
 * $4-$9 as well, so this is a register rotation with no stack slots.  The
 * loader cannot depend on the libc it loads, so it carries its own shim.
 */
    .globl __astia_raw6
    .hidden __astia_raw6
    .ent __astia_raw6
__astia_raw6:
    move    $2, $4
    move    $4, $5
    move    $5, $6
    move    $6, $7
    move    $7, $8
    move    $8, $9
    move    $9, $10
    syscall
    jr      $31
     nop
    .end __astia_raw6

    .section .note.GNU-stack,"",@progbits
