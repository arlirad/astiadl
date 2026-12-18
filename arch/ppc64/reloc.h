#pragma once

/* PowerPC64 (ELFv2) dynamic relocation types used by the interpreter. */
enum {
    LD_R_NONE      = 0,
    LD_R_ABS       = 38,  /* R_PPC64_ADDR64 */
    LD_R_COPY      = 19,  /* R_PPC64_COPY */
    LD_R_GLOB_DAT  = 20,  /* R_PPC64_GLOB_DAT */
    LD_R_JUMP_SLOT = 21,  /* R_PPC64_JMP_SLOT */
    LD_R_RELATIVE  = 22,  /* R_PPC64_RELATIVE */
    LD_R_DTPMOD64  = 68,  /* R_PPC64_DTPMOD64 */
    LD_R_DTPOFF64  = 78,  /* R_PPC64_DTPREL64 */
    LD_R_TPOFF64   = 80,  /* R_PPC64_TPREL64 */
    LD_R_TPOFF32   = 0,   /* the ppc64 ABI has no 32-bit TPREL */
    LD_R_IRELATIVE = 248, /* R_PPC64_IRELATIVE */
};
