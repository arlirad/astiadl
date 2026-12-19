#pragma once

/* PowerPC32 (SysV ABI, big endian) dynamic relocation types used by the
 * interpreter.  PowerPC ELF32 uses Elf32_Rela entries with an explicit
 * addend, unlike the REL-based 32-bit ports (i686, ARMv7, MIPS, SPARC). */
enum {
    LD_R_NONE      = 0,
    LD_R_ABS       = 1,   /* R_PPC_ADDR32 */
    LD_R_COPY      = 19,  /* R_PPC_COPY */
    LD_R_GLOB_DAT  = 20,  /* R_PPC_GLOB_DAT */
    LD_R_JUMP_SLOT = 21,  /* R_PPC_JMP_SLOT */
    LD_R_RELATIVE  = 22,  /* R_PPC_RELATIVE */
    LD_R_DTPMOD64  = 68,  /* R_PPC_DTPMOD32 */
    LD_R_TPOFF64   = 73,  /* R_PPC_TPREL32; pointer-sized write */
    LD_R_DTPOFF64  = 78,  /* R_PPC_DTPREL32 */
    LD_R_TPOFF32   = 73,  /* same relocation, 32-bit write */
    LD_R_IRELATIVE = 248, /* R_PPC_IRELATIVE */
    LD_R_JMP_IREL  = 0,   /* no ppc32 form: aliases NONE and is skipped */
};

/* Notes:
 * - R_PPC_RELATIVE is the only dynamic relocation the kernel applies when it
 *   maps an image, so the interpreter still self-relocates from AT_BASE.
 * - The 16-bit TPREL/DTPREL forms are link-time instruction relocations and
 *   never appear in a dynamic section; a DSO carries the 32-bit word forms.
 * - DT_RELR is not produced (no -z pack-relative-relocs); if it is ever
 *   enabled the loader needs an explicit RELR pass. */
