#pragma once

/* ARM ELF dynamic relocation types used by the interpreter. */
enum {
    LD_R_NONE      = 0,
    LD_R_ABS       = 2,   /* R_ARM_ABS32 */
    LD_R_COPY      = 20,  /* R_ARM_COPY */
    LD_R_GLOB_DAT  = 21,  /* R_ARM_GLOB_DAT */
    LD_R_JUMP_SLOT = 22,  /* R_ARM_JUMP_SLOT */
    LD_R_RELATIVE  = 23,  /* R_ARM_RELATIVE */
    LD_R_TPOFF64   = 19,  /* R_ARM_TLS_TPOFF32; pointer-sized write */
    LD_R_DTPMOD64  = 17,  /* R_ARM_TLS_DTPMOD32 */
    LD_R_DTPOFF64  = 18,  /* R_ARM_TLS_DTPOFF32 */
    LD_R_TPOFF32   = 19,  /* same relocation, 32-bit write */
    LD_R_IRELATIVE = 160, /* R_ARM_IRELATIVE */
};
