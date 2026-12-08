#pragma once

/* AArch64 dynamic relocation types used by the interpreter.  The ELF r_info
 * field is the same; only the numbering differs from x86-64. */
enum {
    LD_R_NONE       = 0,    /* R_AARCH64_NONE */
    LD_R_ABS        = 257,  /* R_AARCH64_ABS64 */
    LD_R_COPY       = 1024, /* R_AARCH64_COPY */
    LD_R_GLOB_DAT   = 1025, /* R_AARCH64_GLOB_DAT */
    LD_R_JUMP_SLOT  = 1026, /* R_AARCH64_JUMP_SLOT */
    LD_R_RELATIVE   = 1027, /* R_AARCH64_RELATIVE */
    LD_R_DTPMOD64   = 1028, /* R_AARCH64_TLS_DTPMOD64 */
    LD_R_DTPOFF64   = 1029, /* R_AARCH64_TLS_DTPREL64 */
    LD_R_TPOFF64    = 1030, /* R_AARCH64_TLS_TPREL64 */
    /* AArch64 has no 32-bit TPOFF form; this value never matches a real
     * relocation and keeps the shared switch complete. */
    LD_R_TPOFF32    = 0x7fffffffu,
    LD_R_IRELATIVE  = 1032, /* R_AARCH64_IRELATIVE */
};
