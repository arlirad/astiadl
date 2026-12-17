#pragma once

/* i386 dynamic relocation types used by the interpreter. */
enum {
    LD_R_NONE      = 0,
    LD_R_ABS       = 1, /* R_386_32 */
    LD_R_COPY      = 5, /* R_386_COPY */
    LD_R_GLOB_DAT  = 6,
    LD_R_JUMP_SLOT = 7,
    LD_R_RELATIVE  = 8,
    LD_R_TPOFF64   = 14, /* R_386_TLS_TPOFF */
    LD_R_DTPMOD64  = 35, /* R_386_TLS_DTPMOD32 */
    LD_R_DTPOFF64  = 36, /* R_386_TLS_DTPOFF32 */
    LD_R_TPOFF32   = 37, /* R_386_TLS_TPOFF32 */
    LD_R_IRELATIVE = 42, /* R_386_IRELATIVE */
};
