#pragma once

/* SPARC V8 dynamic relocation types used by the interpreter. */
enum {
    LD_R_NONE      = 0,
    LD_R_ABS       = 3,   /* R_SPARC_32 */
    LD_R_COPY      = 19,  /* R_SPARC_COPY */
    LD_R_GLOB_DAT  = 20,
    LD_R_JUMP_SLOT = 21,
    LD_R_RELATIVE  = 22,
    LD_R_TPOFF64   = 40,  /* R_SPARC_TLS_TPOFF32; pointer-sized write */
    LD_R_DTPMOD64  = 38,  /* R_SPARC_TLS_DTPMOD32 */
    LD_R_DTPOFF64  = 39,  /* R_SPARC_TLS_DTPOFF32 */
    LD_R_TPOFF32   = 40,  /* same relocation, 32-bit write */
    LD_R_IRELATIVE = 249,
};
