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
    LD_R_TPOFF64   = 73,  /* R_PPC64_TPREL64 */
    LD_R_TPOFF32   = 0,   /* no 32-bit TPREL: aliases NONE, skipped */
    LD_R_IRELATIVE = 248, /* R_PPC64_IRELATIVE */
    LD_R_JMP_IREL  = 247, /* R_PPC64_JMP_IREL: handled as IRELATIVE */
};

/* Notes:
 * - R_PPC64_TOC (51) is not emitted dynamically for lld-built ELFv2 DSOs
 *   (.TOC. is local and its slots are covered by R_PPC64_RELATIVE), so it
 *   has no class here.
 * - The 16-bit TPREL forms are link-time instruction relocations and are
 *   unsupported; a DSO carries the 64-bit TPREL/DTPMOD/DTPREL forms.
 * - DT_RELR is not produced (no -z pack-relative-relocs); if it is ever
 *   enabled the loader needs an explicit RELR pass. */
