/*
 * Interpreter entry for MIPS O32.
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
    .cpload $31
    move    $4, $sp
    jal     ld_main
     nop
    jr      $2
     nop
    .end ld_start

/*
 * Raw trap for the loader's own syscalls.  MIPS O32 keeps the number in $2,
 * the arguments in $4-$7 plus the stack slots at 16($sp) and 20($sp), and
 * returns the result in $2 (negative errno on failure).  The C ABI passes the
 * number and the first four arguments in $4-$7 with the rest on the stack, so
 * shift everything into place first.  The loader cannot depend on the libc it
 * loads, so it carries its own copy of the shim.
 */
    .globl __astia_raw6
    .hidden __astia_raw6
    .ent __astia_raw6
__astia_raw6:
    move    $2, $4
    move    $4, $5
    move    $5, $6
    move    $6, $7
    lw      $7, 16($sp)
    lw      $8, 20($sp)
    sw      $8, 16($sp)
    lw      $8, 24($sp)
    sw      $8, 20($sp)
    syscall
    jr      $31
     nop
    .end __astia_raw6

    .section .note.GNU-stack,"",@progbits
