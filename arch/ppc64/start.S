/*
 * Interpreter entry for ppc64 (ELFv2, big endian).
 *
 * r1 still holds the kernel-built startup frame.  The interpreter is a
 * shared object entered at its global entry point (r12 = entry), so the
 * standard prologue establishes r2 (TOC) before any C code runs.  The GEP
 * prologue only computes a link-time difference, so it is safe before the
 * loader's own relocations are applied; those come next:
 *
 *   1. Walk the startup frame's auxv for AT_BASE (the interpreter's load
 *      bias - the kernel maps the interpreter but leaves its relocations to
 *      us).
 *   2. Read the interpreter's own PT_DYNAMIC from the ELF header at AT_BASE.
 *   3. Apply DT_RELA entries of type R_PPC64_RELATIVE (the only dynamic
 *      relocations a -Bsymbolic ELFv2 DSO of ours carries).
 *
 * Then ld_main runs on the startup frame and returns the payload entry,
 * which is branched to with r12 set for its own global entry.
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

    /* r14 = startup frame; walk it to the auxv. */
    mr 14, 1
    ld 15, 0(14)          /* argc */
    addi 16, 14, 8        /* argv */
    sldi 17, 15, 3
    add 16, 16, 17
    addi 16, 16, 8        /* envp = &argv[argc + 1] */
1:
    ld 17, 0(16)          /* envp[i] */
    cmpdi 17, 0
    beq 2f
    addi 16, 16, 8
    b 1b
2:
    addi 16, 16, 8        /* auxv */

    /* r15 = AT_BASE (interpreter load address). */
    li 15, 0
3:
    ld 17, 0(16)          /* a_type */
    ld 18, 8(16)          /* a_val */
    cmpdi 17, 7           /* AT_BASE */
    bne 4f
    mr 15, 18
    b 5f
4:
    cmpdi 17, 0           /* AT_NULL */
    bne 6f
    b 5f
6:
    addi 16, 16, 16
    b 3b
5:
    cmpdi 15, 0
    beq 9f                /* no interpreter base: nothing to relocate */

    /* ELF header at AT_BASE: e_phoff(32), e_phentsize(54), e_phnum(56). */
    ld 16, 32(15)         /* e_phoff */
    add 16, 16, 15        /* phdr table */
    lhz 17, 54(15)        /* e_phentsize */
    lhz 18, 56(15)        /* e_phnum */

    /* Find PT_DYNAMIC; r19 = its address. */
    li 19, 0
7:
    cmpdi 18, 0
    beq 8f
    lwz 20, 0(16)         /* p_type */
    cmpwi 20, 2           /* PT_DYNAMIC */
    bne 10f
    ld 19, 16(16)         /* p_vaddr */
    add 19, 19, 15
    b 8f
10:
    add 16, 16, 17
    addi 18, 18, -1
    b 7b
8:
    cmpdi 19, 0
    beq 9f

    /* Dynamic entries: r16 RELA, r17 RELASZ, r18 RELACOUNT. */
    li 16, 0
    li 17, 0
    li 18, 0
11:
    ld 20, 0(19)         /* d_tag */
    ld 21, 8(19)         /* d_val */
    cmpdi 20, 0
    beq 12f
    cmpdi 20, 7          /* DT_RELA */
    bne 13f
    mr 16, 21
    add 16, 16, 15      /* the table pointer is link-time: add the bias */
    b 14f
13:
    cmpdi 20, 8          /* DT_RELASZ */
    bne 15f
    mr 17, 21
    b 14f
15:
    lis 22, 0x6fff
    ori 22, 22, 0xfff9   /* DT_RELACOUNT */
    cmpld 20, 22
    bne 14f
    mr 18, 21
14:
    addi 19, 19, 16
    b 11b
12:
    cmpdi 16, 0
    beq 9f
    /* r18 (RELACOUNT) is authoritative; the RELATIVE entries come first in
       the table, so iterate exactly those.  Elf64_Rela is 24 bytes. */

    /* RELACOUNT is optional in the ELF spec: walk RELASZ and filter. */
    li 20, 0
16:
    cmpld 20, 17        /* offset vs RELASZ */
    bge 9f
    add 21, 16, 20      /* &rela[i] */
    ld 22, 0(21)        /* r_offset */
    ld 23, 8(21)        /* r_info */
    ld 24, 16(21)       /* r_addend */
    clrldi 23, 23, 32    /* type = r_info low 32 (ELFv2) */
    cmpwi 23, 22        /* R_PPC64_RELATIVE */
    bne 18f
    add 22, 22, 15      /* base + r_offset */
    add 24, 24, 15      /* base + r_addend */
    std 24, 0(22)
    b 17f
18:
    trap                /* unexpected dynamic relocation: do not skip it */
17:
    addi 20, 20, 24
    b 16b
9:
    mr 31, 1
    /* ld_main is an ELFv2 callee: its prologue stores LR at 16(caller_sp)
       BEFORE allocating its frame.  With the startup frame as the linkage
       area that store overwrites argv[1]/argv[2] (astiakrn#952).  Give the
       call its own frame; the startup frame stays untouched below it. */
    stdu 1, -32(1)
    mr 3, 31
    bl ld_main
    nop
    mr 1, 31
    mr 12, 3
    mtctr 3
    bctr
    .size ld_start, .-ld_start
