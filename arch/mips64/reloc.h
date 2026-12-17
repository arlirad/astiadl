#pragma once

/* MIPS64 (N64) dynamic relocation types used by the interpreter.  The N64
 * ABI applies the word-sized relocations to 64-bit slots, which matches the
 * shared code's uintptr_t writes. */
enum {
    LD_R_NONE      = 0,
    LD_R_ABS       = 18,  /* R_MIPS_64 */
    LD_R_COPY      = 126, /* R_MIPS_COPY */
    LD_R_GLOB_DAT  = 51,  /* R_MIPS_GLOB_DAT */
    LD_R_JUMP_SLOT = 127, /* R_MIPS_JUMP_SLOT */
    LD_R_RELATIVE  = 3,   /* R_MIPS_REL32; sym == 0 means base-relative */
    LD_R_TPOFF64   = 48,  /* R_MIPS_TLS_TPREL64 */
    LD_R_DTPMOD64  = 40,  /* R_MIPS_TLS_DTPMOD64 */
    LD_R_DTPOFF64  = 41,  /* R_MIPS_TLS_DTPREL64 */
    LD_R_TPOFF32   = 47,  /* R_MIPS_TLS_TPREL32 */
    LD_R_IRELATIVE = 0,   /* not used by the MIPS ABI */
};
