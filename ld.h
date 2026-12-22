#pragma once

#include <stddef.h>
#include <stdint.h>

/* The ELF subset the linker needs, for either class.  Deliberately not
 * <elf.h>: this runs freestanding, and the layout is the ABI, not the host's
 * headers.  Address-sized fields are uintptr_t, so the same definitions are
 * the ELF64 layout on 64-bit targets and the ELF32 layout on 32-bit ones.
 * Phdr and Sym order their fields differently between the classes (flags,
 * value/size), so those two spell out each class's layout explicitly. */
typedef uintptr_t ld_addr;

typedef struct {
    unsigned char e_ident[16];
    uint16_t      e_type;
    uint16_t      e_machine;
    uint32_t      e_version;
    ld_addr       e_entry;
    ld_addr       e_phoff;
    ld_addr       e_shoff;
    uint32_t      e_flags;
    uint16_t      e_ehsize;
    uint16_t      e_phentsize;
    uint16_t      e_phnum;
    uint16_t      e_shentsize;
    uint16_t      e_shnum;
    uint16_t      e_shstrndx;
} ld_ehdr;

typedef struct {
    uint32_t p_type;
#if UINTPTR_MAX == UINT64_MAX
    uint32_t p_flags;
#endif
    ld_addr p_offset;
    ld_addr p_vaddr;
    ld_addr p_paddr;
    ld_addr p_filesz;
    ld_addr p_memsz;
#if UINTPTR_MAX != UINT64_MAX
    uint32_t p_flags;
#endif
    ld_addr p_align;
} ld_phdr;

typedef struct {
    intptr_t d_tag;
    ld_addr  d_val;
} ld_dyn;

typedef struct {
    uint32_t st_name;
#if UINTPTR_MAX == UINT64_MAX
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
#endif
    ld_addr st_value;
    ld_addr st_size;
#if UINTPTR_MAX != UINT64_MAX
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
#endif
} ld_sym;

/* Legacy ELF64-era names kept for the kernel integration tests
 * (dl_symcount_test, dl_unload_host); class-neutral code should use the
 * ld_ names. */
typedef ld_dyn  Elf64_Dyn;
typedef ld_phdr Elf64_Phdr;
typedef ld_sym  Elf64_Sym;

/* MIPS64 (N64) is ELF64 but uses Rel: the addend lives at the relocated
 * word, as on the 32-bit ports. */
#if defined(__mips64) || defined(__mips64__)
#define LD_REL_IN_FIELD 1
#else
#define LD_REL_IN_FIELD 0
#endif

/* ELF64 and PowerPC ELF32 call it Rela and carry the addend in the entry;
 * the other ELF32 ports use Rel and store the addend at the relocated word. */
typedef struct {
    ld_addr r_offset;
    ld_addr r_info;
#if UINTPTR_MAX == UINT64_MAX && !LD_REL_IN_FIELD
    int64_t r_addend;
#elif defined(__powerpc__)
    int32_t r_addend;
#endif
} ld_reloc;

/* The versioning structures have the same layout in both classes. */
typedef struct {
    uint16_t vn_version;
    uint16_t vn_cnt;
    uint32_t vn_file;
    uint32_t vn_aux;
    uint32_t vn_next;
} ld_verneed;

typedef struct {
    uint32_t vna_hash;
    uint16_t vna_flags;
    uint16_t vna_other;
    uint32_t vna_name;
    uint32_t vna_next;
} ld_vernaux;

typedef struct {
    uint16_t vd_version;
    uint16_t vd_flags;
    uint16_t vd_ndx;
    uint16_t vd_cnt;
    uint32_t vd_hash;
    uint32_t vd_aux;
    uint32_t vd_next;
} ld_verdef;

typedef struct {
    uint32_t vda_name;
    uint32_t vda_next;
} ld_verdaux;

#if UINTPTR_MAX == UINT64_MAX
#define LD_R_SYM(info) ((uint32_t) ((info) >> 32))
#if LD_REL_IN_FIELD
/* MIPS64 packs up to three relocation types into r_info
 * (R_MIPS_REL32/R_MIPS_64 is 0x1203); the primary type is the low byte. */
#define LD_R_TYPE(info) ((uint32_t) ((info) & 0xffu))
#else
#define LD_R_TYPE(info) ((uint32_t) ((info) & 0xffffffffu))
#endif
#else
#define LD_R_SYM(info) ((uint32_t) ((info) >> 8))
#define LD_R_TYPE(info) ((uint32_t) ((info) & 0xffu))
#endif

/* The addend of ENTRY, given the relocation target (where). */
static inline uint64_t ld_reloc_addend(const ld_reloc* entry, const void* where) {
#if UINTPTR_MAX == UINT64_MAX && !LD_REL_IN_FIELD
    (void) where;

    return (uint64_t) entry->r_addend;
#elif defined(__powerpc__)
    (void) where;

    return (uint64_t) (int64_t) entry->r_addend;
#else
    (void) entry;

    return (uint64_t) * (const uintptr_t*) where;
#endif
}

enum {
    PT_LOAD      = 1,
    PT_DYNAMIC   = 2,
    PT_PHDR      = 6,
    PT_TLS       = 7,
    PT_GNU_RELRO = 0x6474e552,
};

enum {
    PF_X = 1,
    PF_W = 2,
    PF_R = 4,
};

enum {
    DT_NULL             = 0,
    DT_NEEDED           = 1,
    DT_PLTRELSZ         = 2,
    DT_HASH             = 4,
    DT_STRTAB           = 5,
    DT_SYMTAB           = 6,
    DT_RELA             = 7,
    DT_RELASZ           = 8,
    DT_RELAENT          = 9,
    DT_REL              = 17,
    DT_RELSZ            = 18,
    DT_RELENT           = 19,
    DT_STRSZ            = 10,
    DT_SYMENT           = 11,
    DT_SONAME           = 14,
    DT_PLTREL           = 20,
    DT_GNU_HASH         = 0x6ffffef5,
    DT_INIT             = 12,
    DT_FINI             = 13,
    DT_INIT_ARRAY       = 25,
    DT_FINI_ARRAY       = 26,
    DT_INIT_ARRAYSZ     = 27,
    DT_FINI_ARRAYSZ     = 28,
    DT_JMPREL           = 23,
    DT_VERSYM           = 0x6ffffff0,
    DT_VERDEF           = 0x6ffffffc,
    DT_VERDEFNUM        = 0x6ffffffd,
    DT_VERNEED          = 0x6ffffffe,
    DT_VERNEEDNUM       = 0x6fffffff,
    DT_PLTGOT           = 3,
    DT_MIPS_LOCAL_GOTNO = 0x7000000a,
    DT_MIPS_GOTSYM      = 0x70000013,
    DT_BIND_NOW         = 24,
    DT_FLAGS            = 30,
    DT_FLAGS_1          = 0x6ffffffb,
};

enum {
    DF_BIND_NOW = 0x8,
    DF_1_NOW    = 0x1,
};

/* Symbol type from st_info & 0xf. */
enum { LD_STT_GNU_IFUNC = 10 };

/* Auxiliary vector tags. */
enum {
    AT_NULL   = 0,
    AT_PHDR   = 3,
    AT_PHENT  = 4,
    AT_PHNUM  = 5,
    AT_BASE   = 7,
    AT_ENTRY  = 9,
    AT_EXECFN = 31,
    /* astia extensions: the static TLS arena the kernel reserved. */
    AT_ASTIA_TLS_BASE     = 0x41,
    AT_ASTIA_TLS_TP       = 0x42,
    AT_ASTIA_TLS_LIMIT    = 0x43,
    AT_ASTIA_PAYLOAD_BASE = 0x44,
    /* Nonzero when the kernel applied the payload's RELATIVE relocations. */
    AT_ASTIA_EXEC_RELOCATED = 0x45,
};

/* Symbol types: only the one the linker distinguishes matters. */
#define LD_STT_GNU_IFUNC 10

#define LD_MAX_MODULES 32
#define LD_MAX_HANDLES 16
#define LD_MAX_IFUNCS 64
#define LD_PATH_MAX 64

typedef struct {
    uint64_t base;
    /* Absolute executable PT_LOAD bounds; vaddr_end is bias-relative. */
    uint64_t          text_start;
    uint64_t          text_end;
    uint64_t          vaddr_end;
    const ld_phdr*    phdr;
    uint32_t          phnum;
    uint64_t          span;
    const ld_dyn*     dynamic_section;
    uint64_t          dynamic_size;
    const char*       strtab;
    uint64_t          strtab_size;
    const ld_sym*     symtab;
    const uint32_t*   hash;     /* DT_HASH, when present */
    const uint32_t*   gnu_hash; /* DT_GNU_HASH, when present */
    const char*       soname;
    const uint16_t*   versym;  /* DT_VERSYM, when present */
    const ld_verneed* verneed; /* DT_VERNEED, when present */
    uint32_t          verneednum;
    const ld_verdef*  verdef; /* DT_VERDEF, when present */
    uint32_t          verdefnum;
    const ld_reloc*   rela;
    uint64_t          rela_size;
    const ld_reloc*   jmprel;
    uint64_t          pltrel_size;
    uint64_t          pltrel_count;
    uint64_t          pltrel;
    ld_addr*          pltgot;
    uint64_t          pending_plt;
    int               lazy;
    ld_addr           init;
    const ld_addr*    init_array;
    uint64_t          init_array_size;
    ld_addr           fini;
    const ld_addr*    fini_array;
    uint64_t          fini_array_size;
    uint32_t          symbol_count;
    uint32_t          id;
    /* PT_TLS template and the static-TLS offset assigned to this module. */
    uint64_t tls_vaddr;
    uint64_t tls_filesz;
    uint64_t tls_memsz;
    uint64_t tls_align;
    int64_t  tls_offset;
    /* Absolute PT_GNU_RELRO start (base + p_vaddr) and its p_memsz. */
    uint64_t relro_start;
    uint64_t relro_size;
    /* Registry and handle state. */
    int used;
    int startup;
    int dynamic;
    int prelinked;
    /* The kernel already applied this image's RELATIVE relocations at
       exec time; biasing them again would double the load bias. */
    int      kernel_relocated;
    int      tls_static;
    int      nodelete;
    int      in_global;
    int      pending;
    int      finalized;
    uint32_t refcount;
    char     name[LD_PATH_MAX];
} ld_module;
