/*
 * Interpreter entry.  %esp still holds the kernel-built startup frame; keep
 * it, run the linker on a 16-byte aligned stack, then restore it before
 * entering the payload so argc/argv/auxv are where its _start expects them.
 */
    .text
    .globl ld_start
    .hidden ld_main
    .type ld_start, @function
ld_start:
    call    1f
1:
    popl    %ebx
    addl    $_GLOBAL_OFFSET_TABLE_+[.-1b], %ebx

    movl    %esp, %eax
    movl    %eax, ld_saved_stack@GOTOFF(%ebx)
    andl    $-16, %esp
    subl    $12, %esp
    pushl   %eax
    call    ld_main
    addl    $16, %esp
    movl    ld_saved_stack@GOTOFF(%ebx), %esp
    jmp     *%eax
    .size ld_start, .-ld_start

/*
 * Raw trap for the loader's own syscalls.  The C ABI passes everything on
 * the stack; the kernel reads eax = number, ebx/ecx/edx/esi/edi/ebp =
 * a0-a5 from the saved frame.  The loader cannot depend on the libc it
 * loads, so it carries its own copy of the shim.
 */
    .globl __astia_raw6
    .hidden __astia_raw6
    .type __astia_raw6, @function
__astia_raw6:
    pushl   %ebp
    pushl   %edi
    pushl   %esi
    pushl   %ebx
    movl    20(%esp), %eax
    movl    24(%esp), %ebx
    movl    28(%esp), %ecx
    movl    32(%esp), %edx
    movl    36(%esp), %esi
    movl    40(%esp), %edi
    movl    44(%esp), %ebp
    int     $0x80
    popl    %ebx
    popl    %esi
    popl    %edi
    popl    %ebp
    ret
    .size __astia_raw6, .-__astia_raw6

    .section .bss
    .align 4
ld_saved_stack:
    .long 0
