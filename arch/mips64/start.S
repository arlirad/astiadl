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
     * $25 is the PIC anchor the compiler prologue derives the GOT from, so
     * it must hold the run-time address of ld_main, not its link-time
     * value: GOT slots for local symbols are filled in statically by the
     * linker and carry no dynamic relocation to fix them up.  The load
     * bias comes from AT_BASE, which the kernel sets to the interpreter's
     * load address; walk argc/argv/envp to the auxv pairs and pick type 7.
     */
    move    $2, $sp
    ld      $3, 0($2)          # argc
    daddiu  $2, $2, 8
    daddiu  $3, $3, 1          # argv includes the trailing null
    dsll    $3, $3, 3
    daddu   $2, $2, $3       # -> envp[0]

2:  ld      $3, 0($2)
    beqz    $3, 3f
     daddiu $2, $2, 8
    b       2b
     nop

3:  move    $5, $zero        # load bias, 0 if AT_BASE is missing

4:  ld      $3, 0($2)
    beqz    $3, 6f
     nop
    daddiu  $3, $3, -7        # AT_BASE
    bnez    $3, 4b
     daddiu $2, $2, 16
    ld      $5, -8($2)

6:  move    $4, $sp
    ld      $25, %call16(ld_main)($gp)
    daddu   $25, $25, $5
    jalr    $25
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
