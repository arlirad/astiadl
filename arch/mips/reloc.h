#pragma once

/* MIPS O32 dynamic relocation types used by the interpreter. */
enum {
    LD_R_NONE      = 0,
    LD_R_ABS       = 2,   /* R_MIPS_32 */
    LD_R_COPY      = 126, /* R_MIPS_COPY */
    LD_R_GLOB_DAT  = 51,  /* R_MIPS_GLOB_DAT */
    LD_R_JUMP_SLOT = 127, /* R_MIPS_JUMP_SLOT */
    LD_R_RELATIVE  = 3,   /* R_MIPS_REL32; sym == 0 means base-relative */
    LD_R_TPOFF64   = 47,  /* R_MIPS_TLS_TPREL */
    LD_R_DTPMOD64  = 38,  /* R_MIPS_TLS_DTPMOD32 */
    LD_R_DTPOFF64  = 39,  /* R_MIPS_TLS_DTPOFF32 */
    LD_R_TPOFF32   = 47,  /* R_MIPS_TLS_TPREL */
    LD_R_IRELATIVE = 0,   /* not used by the MIPS ABI */
};
