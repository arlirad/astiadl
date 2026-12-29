/*
 * ld.astia.so — the userspace ELF interpreter and dynamic loader.
 *
 * The kernel already loaded (and RELATIVE-relocated) the payload and this
 * interpreter.  The linker's job is the part the kernel refuses to do:
 * resolve DT_NEEDED through dlmap, look symbols up in the loaded images,
 * and apply the payload's GLOB_DAT/JUMP_SLOT/64 relocations before jumping
 * to AT_ENTRY.  GNU IFUNC symbols resolve in two phases: relocation queues
 * the resolver, then, once every image is relocated and before any
 * DT_INIT, the resolvers run and their results land in the slots.
 *
 * At startup the module table is populated from the payload, its DT_NEEDED
 * closure, and finally this interpreter (prelinked: its relocations were
 * resolved at link time).  The same table backs the public dlopen family:
 * handles reference a module and its dependency closure, dlopen maps and
 * relocates a new group, and dlclose finalizes and (when the process is
 * quiescent) unmaps modules nobody references any more.
 *
 * Scopes: RTLD_LOCAL (the default) keeps a loaded group out of the default
 * symbol scope; RTLD_GLOBAL adds every module in the group to it.  dlsym on
 * a handle searches the root and then the stored dependency-first group;
 * dlsym with RTLD_DEFAULT searches used, non-prelinked global modules in load
 * order.  RTLD_NODELETE keeps a group mapped after its last handle closes.
 * Modes outside the supported set, and RTLD_LAZY|RTLD_NOW together, are
 * rejected with a dlerror() message.
 *
 * The handle group is post-order (dependencies before dependents, root last);
 * initialization walks it forward and finalization walks it backward.
 *
 * Unload: dlclose decrements the group, finds the loadable candidate set,
 * runs DT_FINI/DT_FINI_ARRAY dependents-first, then rechecks every candidate
 * immediately before astia_dlunmap.  A commit requires refcount zero, no used
 * DT_NEEDED reference, no live handle, exactly one live thread
 * (astia_thread_count), no installed signal handler, and the dlclose caller
 * not executing inside the image.  A module that fails any check is kept
 * mapped, dropped from the global scope, marked pending, and marked
 * finalized; the handle stays reserved so a later dlclose of that handle
 * re-attempts only the unmap and releases the handle once every pending
 * module is gone.  Deferred unloads return 0; a failing astia_dlunmap keeps
 * the same pending retry state but is reported through dlerror and -1.
 * Reopening a finalized retained module re-runs its
 * initializers (and those of finalized retained dependencies)
 * dependency-first and clears finalized/pending.  Re-entry from an
 * initializer, a finalizer, or an IFUNC resolver is allowed: the loader is
 * single-threaded by contract, so a depth counter replaces the old busy
 * guard, the in-flight group is pinned against nested unmapping, and the one
 * refused recursion is dlopen of a module whose own initializer is still on
 * the stack.  A finalizer that installs a handler or creates a thread has its
 * unload deferred.
 *
 * Relocations for a dlopen group see only that group's closure plus startup
 * and global-scope modules, so a RTLD_LOCAL image cannot bind to an
 * unrelated local image.
 *
 * dl_iterate_phdr reports every used image in load order (including this
 * prelinked interpreter); the payload has an empty dlpi_name.  Each image
 * reports the cumulative add/remove counters and, when it has PT_TLS, its
 * DTPMOD64 module ID.  A dlopen'ed image containing PT_TLS is rejected until
 * global-dynamic TLS exists.
 *
 * v1: eager binding, no lazy PLT, SysV/GNU hash, direct dependencies only,
 * and (name, version) symbol matching for the DT_VERSYM/DT_VERNEED/DT_VERDEF
 * tables.  PT_GNU_RELRO is applied after relocation, IFUNC resolution and
 * TLS setup, before constructors, including for dlopen'd groups.  At most 32
 * modules, 16 handles, and 64-byte paths.
 * dlopen/dlclose are not safe against concurrent calls; unloading requires a
 * single-threaded, signal-free process.  There is no RTLD_NEXT.
 * Static TLS covers initial-exec DSOs; the per-thread DTV and
 * __tls_get_addr cover global-dynamic DSOs as well.
 */

#include "ld.h"

#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/api/syscalls.h>

#include "aio_wait.h"
#include "error.h"
#include "mode.h"
#include "reloc.h"
#include "ring.h"
#include "symcount.h"

#include <dlfcn.h>

/*
 * clang lowers struct copies and zero-initialisation to memcpy/memset even
 * with -fno-builtin and -fno-plt.  The interpreter runs before any libc is
 * available, so it must carry its own copies.  Hidden visibility matters:
 * a preemptible definition would get a PLT slot that nothing can patch
 * before ld_main runs, and the first call would jump to a link-time stub.
 */
__attribute__((visibility("hidden"))) void* memcpy(void* dest, const void* source,
                                                   unsigned long size) {
    void* result = dest;

#if defined(__aarch64__) || defined(__sparc__) || defined(__arm__) || \
    defined(__mips__) || defined(__powerpc__)
    unsigned char*       out = (unsigned char*) dest;
    const unsigned char* in  = (const unsigned char*) source;

    for (unsigned long i = 0; i < size; ++i) {
        out[i] = in[i];
    }
#else
    __asm__ volatile("rep movsb" : "+D"(dest), "+S"(source), "+c"(size) : : "memory");
#endif

    return result;
}

__attribute__((visibility("hidden"))) void* memset(void* dest, int value,
                                                   unsigned long size) {
    void* result = dest;

#if defined(__aarch64__) || defined(__sparc__) || defined(__arm__) || \
    defined(__mips__) || defined(__powerpc__)
    unsigned char* out = (unsigned char*) dest;

    for (unsigned long i = 0; i < size; ++i) {
        out[i] = (unsigned char) value;
    }
#else
    __asm__ volatile("rep stosb" : "+D"(dest), "+c"(size) : "a"(value) : "memory");
#endif

    return result;
}

static unsigned long ld_strlen(const char* text) {
    unsigned long size = 0;

    while (text[size] != '\0') {
        ++size;
    }

    return size;
}

static int ld_streq(const char* left, const char* right) {
    while (*left != '\0' && *left == *right) {
        ++left;
        ++right;
    }

    return *left == *right;
}

/* ------------------------------------------------------------------ */
/* Minimal file access: the ABI has no open(), so one AIO OPENAT call. */
/* ------------------------------------------------------------------ */

static struct ld_ring g_ring_state;

/* kernel/tests/dl_unload_host.c includes this file and resets the ring handle
   by its historical names; keep them bound to the one state instead of
   duplicating it. */
#define g_ring g_ring_state.ring
#define g_tag g_ring_state.tag

static uint64_t ld_monotonic_ns(void) {
    astia_timespec now;

    if (astia_clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return 0;

    return (uint64_t) now.tv_sec * 1000000000ull + (uint64_t) now.tv_nsec;
}

static const ld_aio_backend g_aio_backend = {
    .sqe_slot   = astia_sqe_slot,
    .sq_publish = astia_sq_publish,
    .submit     = astia_io_submit,
    .yield      = astia_yield,
    .cq_peek    = astia_cq_peek,
    .cq_consume = astia_cq_consume,
    .now_ns     = ld_monotonic_ns,
};

static long aio_op(uint32_t op, int32_t fd, uint32_t flags, uint64_t offset,
                   uint64_t address, uint32_t length, uint32_t aux) {
    /* The ring handle is inherited across fork but the slot is not: acquire
       re-arms it when this process does not own the cached one. */
    astia_rings* ring = ld_ring_acquire(&g_ring_state, (int) astia_getpid());
    if (ring == NULL)
        return -EIO;

    astia_sqe sqe = {0};

    sqe.op        = op;
    sqe.fd        = fd;
    sqe.op_flags  = flags;
    sqe.offset    = offset;
    sqe.address   = address;
    sqe.length    = length;
    sqe.aux       = aux;
    sqe.user_data = ld_ring_next_tag(&g_ring_state);

    const long rc = ld_aio_submit(&g_aio_backend, ring, &sqe);

    if (rc < 0)
        return rc;

    int        timed_out = 0;
    const long result =
        ld_aio_wait(&g_aio_backend, ring, sqe.user_data, &ld_aio_wait_bounds, &timed_out);

    if (timed_out == 0)
        return result;

    /* The ring keeps the cancelled operation's -ECANCELED and the cancel
       acknowledgement; the bounded drain keeps them out of the next call. */
    (void) ld_aio_cancel(&g_aio_backend, ring, sqe.user_data,
                         ld_ring_next_tag(&g_ring_state), &ld_aio_cancel_bounds);

    return result;
}

static void ld_close(long fd) {
    if (fd >= 0)
        (void) aio_op(OP_CLOSE, (int32_t) fd, 0, 0, 0, 0, 0);
}

static long ld_open(const char* path) {
    return aio_op(OP_OPENAT, AT_FDCWD, ASTIA_AIO_O_RDONLY, 0, (uint64_t) (uintptr_t) path,
                  0, 0);
}

/* The loader runs before libc, so startup diagnostics go through the AIO ring
 * as a best-effort write to fd 2 (the console).  Keep them bounded by the same
 * wait budget as every other loader operation. */
static char* ld_text(char* out, const char* text) {
    if (text == 0)
        return out;

    while (*text != '\0') {
        *out++ = *text++;
    }

    return out;
}

static char* ld_number(char* out, long value) {
    if (value < 0) {
        *out++ = '-';
        value  = -value;
    }

    char digits[24];
    int  count = 0;

    do {
        digits[count++] = (char) ('0' + value % 10);
        value /= 10;
    } while (value != 0);

    while (count != 0) {
        *out++ = digits[--count];
    }

    return out;
}

static void ld_report(const char* stage, const char* path, const char* soname,
                      long error) {
    char message[256];

    char* cursor = message;

    cursor    = ld_text(cursor, "dl: ");
    cursor    = ld_text(cursor, stage);
    cursor    = ld_text(cursor, " path=");
    cursor    = ld_text(cursor, path != 0 ? path : "?");
    cursor    = ld_text(cursor, " so=");
    cursor    = ld_text(cursor, soname != 0 && soname[0] != '\0' ? soname : "?");
    cursor    = ld_text(cursor, " error=");
    cursor    = ld_number(cursor, error);
    *cursor++ = '\n';

    (void) aio_op(OP_WRITE, 2, 0, 0, (uint64_t) (uintptr_t) message,
                  (uint32_t) (cursor - message), 0);
}

/* ------------------------------------------------------------------ */
/* Module table                                                        */
/* ------------------------------------------------------------------ */

static ld_module g_modules[LD_MAX_MODULES];
static int       g_module_count;
static uint64_t  g_load_adds;
static uint64_t  g_load_subs;
static uint64_t  g_lazy_bindings;
static int       g_lazy_lock;

extern void ld_lazy_resolve_entry(void) __attribute__((visibility("hidden")));

/* While a dlopen group is being relocated, only its own closure plus
 * startup and global-scope modules may satisfy its symbol references. */
static int g_reloc_scope[LD_MAX_MODULES];
static int g_reloc_scope_count;
static int g_reloc_scope_active;

struct ld_handle {
    int used;
    int pending;

    /* A dlclose frame is running this handle's finalizers.  The entry keeps
       its slot so a nested dlopen cannot reuse it, but it no longer counts as
       a live owner of its modules. */
    int closing;

    int root;
    int refcount;
    int nodelete;
    int ndeps;
    int deps[LD_MAX_MODULES];
};

static struct ld_handle g_handles[LD_MAX_HANDLES];

/* Loader reentrancy.
 *
 * POSIX lets a constructor or destructor call back into the dynamic loader,
 * and dlopen'd libraries routinely resolve or load their own dependencies
 * from an initializer.  The loader is single-threaded by contract
 * (unload_safe refuses to unmap while another thread runs), so re-entry needs
 * no lock; it needs to know which frames are on the stack:
 *
 *   g_loader_depth   entry points in flight.  Zero is idle, non-zero means a
 *                    nested call from DT_INIT/DT_FINI code is running.  Nested
 *                    calls are allowed up to LD_MAX_LOADER_DEPTH, so a runaway
 *                    initializer fails with a diagnostic instead of
 *                    overflowing the stack.
 *   g_init_depth     DT_INIT/DT_FINI runs in flight.
 *   g_pin_mask       modules the in-flight frames still need mapped: the
 *                    group whose constructors run, or the candidates whose
 *                    finalizers run.  A nested dlclose must not unmap a
 *                    pinned module; it records the ordinary deferred
 *                    (pending) state and returns success, and a later dlclose
 *                    retries.  The frame that owns the pin clears it before
 *                    its own unmapping pass.
 *
 * One recursion stays refused: dlopen of a module whose initializer is on the
 * stack.  Its handle is not published until its constructors finish, so a
 * second handle would expose a half-initialized image that the outer frame
 * then retires under the caller.  Everything else, including a constructor
 * that loads, resolves and closes an unrelated library, proceeds normally.
 */
#define LD_MAX_LOADER_DEPTH 32

static int      g_loader_depth;
static int      g_init_depth;
static uint32_t g_pin_mask;

static uint64_t ld_thread_pointer(void);

static void set_error(const char* text) {
    ld_error_set(ld_thread_pointer(), text);
}

static void set_error_path(const char* prefix, const char* path) {
    ld_error_set_path(ld_thread_pointer(), prefix, path);
}

static int loader_enter(const char* too_deep) {
    if (g_loader_depth >= LD_MAX_LOADER_DEPTH) {
        set_error(too_deep);

        return -1;
    }

    ++g_loader_depth;

    return 0;
}

static void loader_leave(void) {
    if (g_loader_depth > 0)
        --g_loader_depth;
}

static uint32_t module_bit(int index) {
    return (uint32_t) 1 << (unsigned) index;
}

static int module_pinned(int index) {
    return (g_pin_mask & module_bit(index)) != 0;
}

/* Pin the modules of `group` for the caller's frame, all of them or only the
 * ones `selected` marks, and return the mask it must restore when its
 * constructors or finalizers are done. */
static uint32_t pin_enter(const int* group, const int* selected, int count) {
    const uint32_t saved = g_pin_mask;

    for (int i = 0; i < count; ++i) {
        if (selected != 0 && !selected[i])
            continue;

        if (group[i] >= 0 && group[i] < LD_MAX_MODULES)
            g_pin_mask |= module_bit(group[i]);
    }

    ++g_init_depth;

    return saved;
}

static void pin_leave(uint32_t saved) {
    --g_init_depth;

    g_pin_mask = saved;
}

static uint64_t dynamic_count(const ld_module* module) {
    return module->dynamic_size / sizeof(ld_dyn);
}

/* The next live entry, or null at DT_NULL or the end of the segment-backed
   table.  Every walk over file-supplied entries goes through this bound. */
static const ld_dyn* dynamic_entry(const ld_module* module, uint64_t index) {
    if (module->dynamic_section == 0 || index >= dynamic_count(module))
        return 0;

    const ld_dyn* entry = &module->dynamic_section[index];

    return entry->d_tag == DT_NULL ? 0 : entry;
}

static uint64_t dyn_tag(const ld_module* module, int64_t tag) {
    for (uint64_t index = 0;; ++index) {
        const ld_dyn* entry = dynamic_entry(module, index);
        if (entry == 0)
            return 0;

        if (entry->d_tag == tag)
            return entry->d_val;
    }
}

/* DT_BIND_NOW carries no value: its presence alone requests eager binding. */
static int dyn_has(const ld_module* module, int64_t tag) {
    for (uint64_t index = 0;; ++index) {
        const ld_dyn* entry = dynamic_entry(module, index);
        if (entry == 0)
            return 0;

        if (entry->d_tag == tag)
            return 1;
    }
}

static int dynamic_terminated(const ld_module* module) {
    for (uint64_t index = 0; index < dynamic_count(module); ++index) {
        if (module->dynamic_section[index].d_tag == DT_NULL)
            return 1;
    }

    return 0;
}

/* Highest mapped address in the image, or zero when a PT_LOAD entry overflows
   the address space.  Every dynamic table and symbol slot must land below it. */
static uint64_t image_extent_end(const ld_phdr* phdr, uint32_t phnum, uint64_t base) {
    uint64_t end = 0;

    for (uint32_t i = 0; i < phnum; ++i) {
        if (phdr[i].p_type != PT_LOAD)
            continue;

        const uint64_t start = base + phdr[i].p_vaddr;
        if (start < base)
            return 0;

        const uint64_t stop = start + phdr[i].p_memsz;
        if (stop < start)
            return 0;

        if (stop > end)
            end = stop;
    }

    return end;
}

/* End of the PT_LOAD segment containing `vaddr`, or zero when no segment
   maps it.  The distance to that end bounds every table the loader indexes. */
static uint64_t load_extent_end(const ld_phdr* phdr, uint32_t phnum, uint64_t vaddr) {
    for (uint32_t i = 0; i < phnum; ++i) {
        if (phdr[i].p_type != PT_LOAD)
            continue;

        const uint64_t start = phdr[i].p_vaddr;
        const uint64_t end   = start + phdr[i].p_memsz;

        if (end < start)
            return 0;

        if (vaddr >= start && vaddr < end)
            return end;
    }

    return 0;
}

/* The whole interval [vaddr, vaddr+size) must lie inside one PT_LOAD with the
   required permissions.  This is the single containment rule for every
   address the loader derives from file data; clamping would silently turn a
   malformed image into a wrong one. */
static int load_range_valid(const ld_phdr* phdr, uint32_t phnum, uint64_t vaddr,
                            uint64_t size, uint32_t required_flags) {
    if (vaddr > UINT64_MAX - size)
        return 0;

    const uint64_t end = vaddr + size;

    for (uint32_t i = 0; i < phnum; ++i) {
        if (phdr[i].p_type != PT_LOAD)
            continue;

        if ((phdr[i].p_flags & required_flags) != required_flags)
            continue;

        /* A segment whose own range wraps cannot contain anything. */
        if (phdr[i].p_vaddr > UINT64_MAX - phdr[i].p_memsz)
            continue;

        const uint64_t segment_end = phdr[i].p_vaddr + phdr[i].p_memsz;

        if (vaddr >= phdr[i].p_vaddr && vaddr < segment_end && end <= segment_end)
            return 1;
    }

    return 0;
}

/* Absolute-address variant for the pointers module_init stores. */
static int module_range_valid(const ld_module* module, const void* pointer, uint64_t size,
                              uint32_t required_flags) {
    const uint64_t address = (uint64_t) (uintptr_t) pointer;

    if (module->phdr == 0 || address < module->base)
        return 0;

    return load_range_valid(module->phdr, module->phnum, address - module->base, size,
                            required_flags);
}

/* The end of the image segment holding `address`, as an absolute address. */
static uint64_t module_extent_end(const ld_module* module, uint64_t address) {
    if (module->phdr == 0 || address < module->base)
        return 0;

    const uint64_t end =
        load_extent_end(module->phdr, module->phnum, address - module->base);

    if (end == 0 || end > UINT64_MAX - module->base)
        return 0;

    return module->base + end;
}

/* ELF string tables end in NUL, so an offset below strtab_size is enough for
   every bounded read to terminate inside the table. */
static int strtab_offset_valid(const ld_module* module, uint64_t offset) {
    return module->strtab != 0 && offset < module->strtab_size;
}

static int image_function_valid(const ld_module* module, uint64_t address) {
    if (address < module->base)
        return 0;

    return load_range_valid(module->phdr, module->phnum, address - module->base, 1, PF_X);
}

static int absolute_address(uint64_t base, uint64_t offset, uint64_t* out) {
    if (base > UINT64_MAX - offset)
        return 0;

    *out = base + offset;

    return 1;
}

/* Walk DT_VERNEED/DT_VERDEF once at load time: every record, auxiliary record
   and name offset has to stay inside the image.  Later lookups then only read
   pointers that this pass accepted. */
static int verneed_table_valid(const ld_module* module) {
    if (module->verneed == 0)
        return module->verneednum == 0 ? 0 : -1;

    const uint64_t start  = (uint64_t) (uintptr_t) module->verneed;
    const uint64_t end    = module_extent_end(module, start);
    uint64_t       cursor = start;

    if (end == 0)
        return -1;

    for (uint64_t index = 0;; ++index) {
        if (cursor > UINT64_MAX - sizeof(ld_verneed))
            return -1;

        const ld_verneed* need = (const ld_verneed*) (uintptr_t) cursor;

        if (!module_range_valid(module, need, sizeof *need, PF_R))
            return -1;

        if (need->vn_cnt != 0) {
            if (cursor > UINT64_MAX - need->vn_aux)
                return -1;

            uint64_t aux_address = cursor + need->vn_aux;

            for (uint32_t aux_index = 0; aux_index < need->vn_cnt; ++aux_index) {
                if (aux_address > UINT64_MAX - sizeof(ld_vernaux))
                    return -1;

                const ld_vernaux* aux = (const ld_vernaux*) (uintptr_t) aux_address;

                if (!module_range_valid(module, aux, sizeof *aux, PF_R) ||
                    !strtab_offset_valid(module, aux->vna_name))
                    return -1;

                if (aux->vna_next == 0) {
                    if (aux_index + 1 < need->vn_cnt)
                        return -1;

                    break;
                }

                if (aux->vna_next < sizeof(ld_vernaux) ||
                    aux_address > UINT64_MAX - aux->vna_next)
                    return -1;

                aux_address += aux->vna_next;
            }
        }

        if (need->vn_next == 0)
            return 0;

        if (module->verneednum != 0 && index + 1 >= module->verneednum)
            return 0;

        if (need->vn_next < sizeof(ld_verneed) || cursor > UINT64_MAX - need->vn_next)
            return -1;

        const uint64_t next = cursor + need->vn_next;
        if (next >= end)
            return -1;

        cursor = next;
    }
}

static int verdef_table_valid(const ld_module* module) {
    if (module->verdef == 0)
        return module->verdefnum == 0 ? 0 : -1;

    const uint64_t start  = (uint64_t) (uintptr_t) module->verdef;
    const uint64_t end    = module_extent_end(module, start);
    uint64_t       cursor = start;

    if (end == 0)
        return -1;

    for (uint64_t index = 0;; ++index) {
        if (cursor > UINT64_MAX - sizeof(ld_verdef))
            return -1;

        const ld_verdef* def = (const ld_verdef*) (uintptr_t) cursor;

        if (!module_range_valid(module, def, sizeof *def, PF_R))
            return -1;

        if (def->vd_cnt != 0) {
            if (cursor > UINT64_MAX - def->vd_aux)
                return -1;

            uint64_t aux_address = cursor + def->vd_aux;

            for (uint32_t aux_index = 0; aux_index < def->vd_cnt; ++aux_index) {
                if (aux_address > UINT64_MAX - sizeof(ld_verdaux))
                    return -1;

                const ld_verdaux* aux = (const ld_verdaux*) (uintptr_t) aux_address;

                if (!module_range_valid(module, aux, sizeof *aux, PF_R) ||
                    !strtab_offset_valid(module, aux->vda_name))
                    return -1;

                if (aux->vda_next == 0) {
                    if (aux_index + 1 < def->vd_cnt)
                        return -1;

                    break;
                }

                if (aux->vda_next < sizeof(ld_verdaux) ||
                    aux_address > UINT64_MAX - aux->vda_next)
                    return -1;

                aux_address += aux->vda_next;
            }
        }

        if (def->vd_next == 0)
            return 0;

        if (module->verdefnum != 0 && index + 1 >= module->verdefnum)
            return 0;

        if (def->vd_next < sizeof(ld_verdef) || cursor > UINT64_MAX - def->vd_next)
            return -1;

        const uint64_t next = cursor + def->vd_next;
        if (next >= end)
            return -1;

        cursor = next;
    }
}

static int module_init(ld_module* module, uint64_t base, const ld_phdr* phdr,
                       uint32_t phnum) {
    module->base            = base;
    module->phdr            = phdr;
    module->phnum           = phnum;
    module->span            = 0;
    module->text_start      = UINT64_MAX;
    module->text_end        = 0;
    module->vaddr_end       = 0;
    module->dynamic_section = 0;
    module->dynamic_size    = 0;
    module->strtab          = 0;
    module->strtab_size     = 0;
    module->symtab          = 0;
    module->hash            = 0;
    module->gnu_hash        = 0;
    module->rela            = 0;
    module->jmprel          = 0;
    module->rela_size       = 0;
    module->pltrel_size     = 0;
    module->pltrel_count    = 0;
    module->pltrel          = 0;
    module->pltgot          = 0;
    module->pending_plt     = 0;
    module->lazy            = 0;
    module->init            = 0;
    module->init_array      = 0;
    module->init_array_size = 0;
    module->fini            = 0;
    module->fini_array      = 0;
    module->fini_array_size = 0;
    module->versym          = 0;
    module->verneed         = 0;
    module->verneednum      = 0;
    module->verdef          = 0;
    module->verdefnum       = 0;
    module->tls_vaddr       = 0;
    module->tls_filesz      = 0;
    module->tls_memsz       = 0;
    module->tls_align       = 0;
    module->tls_offset      = 0;
    module->relro_start     = 0;
    module->relro_size      = 0;
    module->soname          = 0;
    module->used            = 0;
    module->startup         = 0;
    module->dynamic         = 0;
    module->prelinked       = 0;
    module->nodelete        = 0;
    module->in_global       = 0;
    module->pending         = 0;
    module->finalized       = 0;
    module->refcount        = 0;
    module->name[0]         = '\0';
    module->id              = 0;
    module->tls_static      = 0;

    int dynamic_found = 0;
    int tls_found     = 0;

    uint64_t dynamic_offset = 0;
    uint64_t dynamic_size   = 0;

    for (uint32_t i = 0; i < phnum; ++i) {
        if (phdr[i].p_type == PT_TLS) {
            if (tls_found || phdr[i].p_filesz > phdr[i].p_memsz ||
                phdr[i].p_vaddr > UINT64_MAX - phdr[i].p_memsz)
                return -1;

            tls_found = 1;

            uint64_t address = 0;

            if (!absolute_address(base, phdr[i].p_vaddr, &address))
                return -1;

            /* Only the initialized template is read from the image; the
               zero-filled tail is the kernel/DTV arena's responsibility. */
            if (phdr[i].p_filesz != 0 &&
                !load_range_valid(phdr, phnum, phdr[i].p_vaddr, phdr[i].p_filesz, PF_R))
                return -1;

            module->tls_vaddr  = address;
            module->tls_filesz = phdr[i].p_filesz;
            module->tls_memsz  = phdr[i].p_memsz;
            module->tls_align  = phdr[i].p_align;
        }

        if (phdr[i].p_type == PT_GNU_RELRO) {
            /* One RELRO interval per image: a second header would overwrite
               the first and leave half the range writable, so refuse it. */
            if (module->relro_size != 0 || phdr[i].p_memsz == 0 ||
                base > UINT64_MAX - phdr[i].p_vaddr ||
                phdr[i].p_vaddr > UINT64_MAX - phdr[i].p_memsz)
                return -1;

            const uint64_t relro_start = phdr[i].p_vaddr;
            uint64_t       relro_end   = relro_start + phdr[i].p_memsz;
            uint64_t       segment_end = 0;

            for (uint32_t j = 0; j < phnum; ++j) {
                if (phdr[j].p_type != PT_LOAD ||
                    phdr[j].p_vaddr > UINT64_MAX - phdr[j].p_memsz)
                    continue;

                const uint64_t end = phdr[j].p_vaddr + phdr[j].p_memsz;

                if (relro_start >= phdr[j].p_vaddr && relro_start < end) {
                    segment_end = end;

                    break;
                }
            }

            /* The linker rounds RELRO up to the page boundary while the last
               LOAD can end mid-page, so the interval may legitimately stick
               out by less than one page.  Accept that slack and clamp what we
               later protect to the part the segment actually maps. */
            const uint64_t page        = 4096;
            const uint64_t rounded_end = segment_end > UINT64_MAX - (page - 1)
                                             ? UINT64_MAX
                                             : (segment_end + page - 1) & ~(page - 1);

            if (segment_end == 0 || relro_end > rounded_end)
                return -1;

            if (relro_end > segment_end)
                relro_end = segment_end;

            module->relro_start = base + relro_start;
            module->relro_size  = relro_end - relro_start;
        }

        if (phdr[i].p_type == PT_DYNAMIC) {
            /* One PT_DYNAMIC per image: a second header would replace the
               table every DT_* lookup uses. */
            if (dynamic_found || phdr[i].p_filesz == 0 ||
                phdr[i].p_filesz % sizeof(ld_dyn) != 0 ||
                phdr[i].p_filesz > phdr[i].p_memsz ||
                !load_range_valid(phdr, phnum, phdr[i].p_vaddr, phdr[i].p_filesz, PF_R) ||
                base > UINT64_MAX - phdr[i].p_vaddr)
                return -1;

            dynamic_found  = 1;
            dynamic_offset = phdr[i].p_vaddr;
            dynamic_size   = phdr[i].p_filesz;
        }

        if (phdr[i].p_type == PT_LOAD) {
            if (phdr[i].p_vaddr > UINT64_MAX - phdr[i].p_memsz ||
                base > UINT64_MAX - phdr[i].p_vaddr)
                return -1;

            const uint64_t rel_end = phdr[i].p_vaddr + phdr[i].p_memsz;
            const uint64_t start   = base + phdr[i].p_vaddr;

            if (rel_end > UINT64_MAX - base)
                return -1;

            const uint64_t end = base + rel_end;

            if (rel_end > module->vaddr_end)
                module->vaddr_end = rel_end;

            if ((phdr[i].p_flags & PF_X) != 0) {
                if (start < module->text_start)
                    module->text_start = start;

                if (end > module->text_end)
                    module->text_end = end;
            }
        }
    }

    if (!dynamic_found)
        return -1;

    uint64_t dynamic_address = 0;

    if (!absolute_address(base, dynamic_offset, &dynamic_address))
        return -1;

    module->dynamic_section = (const ld_dyn*) (uintptr_t) dynamic_address;
    module->dynamic_size    = dynamic_size;

    if (!dynamic_terminated(module))
        return -1;

    if (image_extent_end(phdr, phnum, base) == 0)
        return -1;

    if (module->text_start > module->text_end)
        module->text_start = module->text_end = 0;

    const uint64_t strtab_offset = dyn_tag(module, DT_STRTAB);
    const uint64_t symtab_offset = dyn_tag(module, DT_SYMTAB);
    const uint64_t hash_offset   = dyn_tag(module, DT_HASH);
    const uint64_t gnu_offset    = dyn_tag(module, DT_GNU_HASH);

    if (strtab_offset == 0 || symtab_offset == 0 || (hash_offset == 0 && gnu_offset == 0))
        return -1;

    uint64_t strtab_size = dyn_tag(module, DT_STRSZ);
    if (strtab_size == 0) {
        /* Older linkers may omit DT_STRSZ; the containing segment still gives
           a hard upper bound for the table. */
        const uint64_t end = load_extent_end(phdr, phnum, strtab_offset);

        if (end == 0 || end <= strtab_offset)
            return -1;

        strtab_size = end - strtab_offset;
    }

    if (strtab_size == 0 ||
        !load_range_valid(phdr, phnum, strtab_offset, strtab_size, PF_R))
        return -1;

    uint64_t strtab_address = 0;

    if (!absolute_address(base, strtab_offset, &strtab_address))
        return -1;

    module->strtab      = (const char*) (uintptr_t) strtab_address;
    module->strtab_size = strtab_size;

    if (module->strtab[strtab_size - 1] != '\0')
        return -1;

    uint64_t symtab_address = 0;

    if (!absolute_address(base, symtab_offset, &symtab_address))
        return -1;

    module->symtab = (const ld_sym*) (uintptr_t) symtab_address;

    const uint64_t symtab_end = load_extent_end(phdr, phnum, symtab_offset);

    if (symtab_end == 0 || symtab_end <= symtab_offset)
        return -1;

    uint64_t hash_bytes = 0;
    uint64_t gnu_bytes  = 0;

    if (hash_offset != 0) {
        if (!load_range_valid(phdr, phnum, hash_offset, 2 * sizeof(uint32_t), PF_R))
            return -1;

        uint64_t hash_address = 0;

        if (!absolute_address(base, hash_offset, &hash_address))
            return -1;

        module->hash = (const uint32_t*) (uintptr_t) hash_address;

        const uint32_t nbucket = module->hash[0];
        const uint32_t nchain  = module->hash[1];

        hash_bytes = ((uint64_t) nbucket + (uint64_t) nchain + 2) * sizeof(uint32_t);

        if (!load_range_valid(phdr, phnum, hash_offset, hash_bytes, PF_R))
            return -1;
    }

    if (gnu_offset != 0) {
        if (!load_range_valid(phdr, phnum, gnu_offset, 4 * sizeof(uint32_t), PF_R))
            return -1;

        uint64_t gnu_address = 0;

        if (!absolute_address(base, gnu_offset, &gnu_address))
            return -1;

        module->gnu_hash = (const uint32_t*) (uintptr_t) gnu_address;

        const uint64_t buckets = module->gnu_hash[0];
        const uint64_t bloom   = module->gnu_hash[2];
        /* Bloom filter entries are Elf_Addr-sized words: two 32-bit words
           each on ELF64, one on ELF32. */
        const uint64_t bloom_words = sizeof(ld_addr) / sizeof(uint32_t);
        const uint64_t prefix      = 4 + bloom * bloom_words + buckets;

        if (prefix > UINT64_MAX / sizeof(uint32_t) ||
            !load_range_valid(phdr, phnum, gnu_offset, prefix * sizeof(uint32_t), PF_R))
            return -1;

        const uint64_t end = load_extent_end(phdr, phnum, gnu_offset);

        if (end == 0 || end <= gnu_offset)
            return -1;

        gnu_bytes = end - gnu_offset;
    }

    /* SysV hash: nbucket, nchain — nchain is the dynamic symbol count.  GNU
       hash alone cannot count undefined imports (they are not hashed), so
       fall back to the .dynsym/.dynstr adjacency when it holds. */
    ld_symcount_input symbols = {
        .symtab       = base + symtab_offset,
        .strtab       = base + strtab_offset,
        .symtab_bytes = symtab_end - symtab_offset,
        .hash         = module->hash,
        .hash_bytes   = hash_bytes,
        .gnu_hash     = module->gnu_hash,
        .gnu_bytes    = gnu_bytes,
    };

    if (ld_symbol_count(&symbols, &module->symbol_count) != 0)
        return -1;

    /* The whole symbol table and every name offset must stay in the image;
       the string table's trailing NUL then bounds every strtab read. */
    if (module->symbol_count != 0) {
        const uint64_t bytes = (uint64_t) module->symbol_count * sizeof(ld_sym);

        if (!load_range_valid(phdr, phnum, symtab_offset, bytes, PF_R))
            return -1;
    }

    for (uint32_t i = 0; i < module->symbol_count; ++i) {
        if (!strtab_offset_valid(module, module->symtab[i].st_name))
            return -1;
    }

    const uint64_t soname = dyn_tag(module, DT_SONAME);
    if (soname != 0) {
        if (!strtab_offset_valid(module, soname))
            return -1;

        module->soname = module->strtab + soname;
    }

    for (uint64_t index = 0;; ++index) {
        const ld_dyn* entry = dynamic_entry(module, index);
        if (entry == 0)
            break;

        if (entry->d_tag == DT_NEEDED && !strtab_offset_valid(module, entry->d_val))
            return -1;
    }

    const uint64_t versym_offset  = dyn_tag(module, DT_VERSYM);
    const uint64_t verneed_offset = dyn_tag(module, DT_VERNEED);
    const uint64_t verdef_offset  = dyn_tag(module, DT_VERDEF);

    if (versym_offset != 0) {
        const uint64_t bytes = (uint64_t) module->symbol_count * sizeof(uint16_t);

        if (!load_range_valid(phdr, phnum, versym_offset, bytes, PF_R))
            return -1;

        uint64_t address = 0;

        if (!absolute_address(base, versym_offset, &address))
            return -1;

        module->versym = (const uint16_t*) (uintptr_t) address;
    }

    module->verneednum = (uint32_t) dyn_tag(module, DT_VERNEEDNUM);
    module->verdefnum  = (uint32_t) dyn_tag(module, DT_VERDEFNUM);

    if (verneed_offset != 0) {
        uint64_t address = 0;

        if (!absolute_address(base, verneed_offset, &address) ||
            !module_range_valid(module, (const void*) (uintptr_t) address,
                                sizeof(ld_verneed), PF_R))
            return -1;

        module->verneed = (const ld_verneed*) (uintptr_t) address;
    }

    if (verdef_offset != 0) {
        uint64_t address = 0;

        if (!absolute_address(base, verdef_offset, &address) ||
            !module_range_valid(module, (const void*) (uintptr_t) address,
                                sizeof(ld_verdef), PF_R))
            return -1;

        module->verdef = (const ld_verdef*) (uintptr_t) address;
    }

    if (verneed_table_valid(module) != 0 || verdef_table_valid(module) != 0)
        return -1;

    uint64_t rela_offset = dyn_tag(module, DT_RELA);
    uint64_t rela_size   = dyn_tag(module, DT_RELASZ);

    /* ELF32 dynamic sections carry REL entries (the addend lives at the
     * target word); the rest of the interpreter handles both forms. */
    if (rela_offset == 0) {
        rela_offset = dyn_tag(module, DT_REL);
        rela_size   = dyn_tag(module, DT_RELSZ);
    }

#if LD_REL_IN_FIELD
    /* This port's ld_reloc is the 16-byte Rel form (the addend lives at the
     * target word): a Rela table would be parsed with the wrong stride, so
     * reject it instead of reading garbage. */
    if (dyn_tag(module, DT_RELA) != 0)
        return -1;
#endif

    const uint64_t jmprel_offset = dyn_tag(module, DT_JMPREL);
    const uint64_t pltrel_size   = dyn_tag(module, DT_PLTRELSZ);
    const uint64_t pltgot_offset = dyn_tag(module, DT_PLTGOT);
    const uint64_t pltrel        = dyn_tag(module, DT_PLTREL);

    if ((rela_offset != 0) != (rela_size != 0) ||
        (jmprel_offset != 0) != (pltrel_size != 0))
        return -1;

    if (rela_offset != 0) {
        if (rela_size % sizeof(ld_reloc) != 0 ||
            !load_range_valid(phdr, phnum, rela_offset, rela_size, PF_R))
            return -1;

        uint64_t address = 0;

        if (!absolute_address(base, rela_offset, &address))
            return -1;

        module->rela      = (const ld_reloc*) (uintptr_t) address;
        module->rela_size = rela_size;
    }

    if (jmprel_offset != 0) {
        if (pltrel_size % sizeof(ld_reloc) != 0 ||
            !load_range_valid(phdr, phnum, jmprel_offset, pltrel_size, PF_R))
            return -1;

        uint64_t address = 0;

        if (!absolute_address(base, jmprel_offset, &address))
            return -1;

        module->jmprel       = (const ld_reloc*) (uintptr_t) address;
        module->pltrel_size  = pltrel_size;
        module->pltrel_count = pltrel_size / sizeof(ld_reloc);
    }

    module->pltrel = pltrel;

    if (pltgot_offset != 0) {
        if (!load_range_valid(phdr, phnum, pltgot_offset, 3 * sizeof(ld_addr),
                              PF_R | PF_W))
            return -1;

        uint64_t address = 0;

        if (!absolute_address(base, pltgot_offset, &address))
            return -1;

        module->pltgot = (ld_addr*) (uintptr_t) address;
    }

    if (pltrel != 0 && pltrel != DT_RELA && pltrel != DT_REL)
        return -1;

    const uint64_t flags  = dyn_tag(module, DT_FLAGS);
    const uint64_t flags1 = dyn_tag(module, DT_FLAGS_1);

    module->lazy = module->jmprel != 0 && !dyn_has(module, DT_BIND_NOW) &&
                   (flags & DF_BIND_NOW) == 0 && (flags1 & DF_1_NOW) == 0;

    /* A lazy slot inside PT_GNU_RELRO could only be patched before RELRO is
       applied.  Bind eagerly instead: apply_rela runs before apply_relro. */
    if (module->lazy && module->relro_size != 0) {
        for (uint64_t i = 0; i < module->pltrel_count; ++i) {
            const ld_reloc* entry = &module->jmprel[i];

            if (LD_R_TYPE(entry->r_info) != LD_R_JUMP_SLOT)
                continue;

            if (entry->r_offset > UINT64_MAX - base)
                continue;

            const uint64_t slot = base + entry->r_offset;

            if (slot >= module->relro_start &&
                slot - module->relro_start < module->relro_size) {
                module->lazy = 0;

                break;
            }
        }
    }

    const uint64_t init          = dyn_tag(module, DT_INIT);
    const uint64_t init_array    = dyn_tag(module, DT_INIT_ARRAY);
    const uint64_t init_array_sz = dyn_tag(module, DT_INIT_ARRAYSZ);
    const uint64_t fini          = dyn_tag(module, DT_FINI);
    const uint64_t fini_array    = dyn_tag(module, DT_FINI_ARRAY);
    const uint64_t fini_array_sz = dyn_tag(module, DT_FINI_ARRAYSZ);

    if ((init_array != 0) != (init_array_sz != 0) ||
        (fini_array != 0) != (fini_array_sz != 0))
        return -1;

    if (init != 0) {
        if (!load_range_valid(phdr, phnum, init, 1, PF_X))
            return -1;

        uint64_t address = 0;

        if (!absolute_address(base, init, &address))
            return -1;

        module->init = address;
    }

    if (fini != 0) {
        if (!load_range_valid(phdr, phnum, fini, 1, PF_X))
            return -1;

        uint64_t address = 0;

        if (!absolute_address(base, fini, &address))
            return -1;

        module->fini = address;
    }

    if (init_array != 0) {
        if (init_array_sz % sizeof(ld_addr) != 0 ||
            !load_range_valid(phdr, phnum, init_array, init_array_sz, PF_R))
            return -1;

        uint64_t address = 0;

        if (!absolute_address(base, init_array, &address))
            return -1;

        module->init_array      = (const ld_addr*) (uintptr_t) address;
        module->init_array_size = init_array_sz;

        for (uint64_t i = 0; i < init_array_sz / sizeof(ld_addr); ++i) {
            if (module->init_array[i] != 0 &&
                !image_function_valid(module, module->init_array[i]))
                return -1;
        }
    }

    if (fini_array != 0) {
        if (fini_array_sz % sizeof(ld_addr) != 0 ||
            !load_range_valid(phdr, phnum, fini_array, fini_array_sz, PF_R))
            return -1;

        uint64_t address = 0;

        if (!absolute_address(base, fini_array, &address))
            return -1;

        module->fini_array      = (const ld_addr*) (uintptr_t) address;
        module->fini_array_size = fini_array_sz;

        for (uint64_t i = 0; i < fini_array_sz / sizeof(ld_addr); ++i) {
            if (module->fini_array[i] != 0 &&
                !image_function_valid(module, module->fini_array[i]))
                return -1;
        }
    }

    return 0;
}

/* dl_iterate_phdr reports these counters as dlpi_adds/dlpi_subs: the number
   of images ever registered and ever retired, not the current population. */
static void module_activate(ld_module* module) {
    if (module->used)
        return;

    module->used = 1;

    ++g_load_adds;
}

static void module_retire(ld_module* module) {
    if (!module->used)
        return;

    module->used      = 0;
    module->in_global = 0;
    module->pending   = 0;
    module->finalized = 0;

    ++g_load_subs;
}

static int relocation_scope_allows(int index) {
    if (!g_reloc_scope_active)
        return 1;

    for (int scope = 0; scope < g_reloc_scope_count; ++scope) {
        if (g_reloc_scope[scope] == index)
            return 1;
    }

    return 0;
}

static const ld_verdaux* verdef_aux(const ld_verdef* def) {
    return (const ld_verdaux*) ((const char*) def + def->vd_aux);
}

static const ld_vernaux* verneed_aux(const ld_verneed* need) {
    return (const ld_vernaux*) ((const char*) need + need->vn_aux);
}

static const ld_verdef* verdef_next(const ld_verdef* def) {
    return def->vd_next != 0 ? (const ld_verdef*) ((const char*) def + def->vd_next) : 0;
}

static const ld_vernaux* vernaux_next(const ld_vernaux* aux) {
    return aux->vna_next != 0 ? (const ld_vernaux*) ((const char*) aux + aux->vna_next)
                              : 0;
}

static const ld_verneed* verneed_next(const ld_verneed* need) {
    return need->vn_next != 0 ? (const ld_verneed*) ((const char*) need + need->vn_next)
                              : 0;
}

/// The version name this module exports for symbol `index`.  A null return
/// means the definition is unversioned (or `index` names a local symbol);
/// *hidden reports the non-default bit so callers can skip a definition the
/// link editor should not pick over the default one.
static const char* define_version_name(const ld_module* module, uint32_t index,
                                       int* hidden) {
    *hidden = 0;

    if (module->versym == 0 || index >= module->symbol_count)
        return 0;

    const uint16_t entry = module->versym[index];
    const uint16_t idx   = entry & 0x7fff;

    *hidden = (entry & 0x8000) != 0;

    if (idx == 0 || module->verdef == 0)
        return 0; /* local symbol, or no definitions to name */

    const ld_verdef* def = module->verdef;

    for (uint32_t i = 0; def != 0; ++i) {
        if (def->vd_ndx == idx)
            return module->strtab + verdef_aux(def)->vda_name;

        if (def->vd_next == 0 || (module->verdefnum != 0 && i + 1 >= module->verdefnum))
            break;

        def = verdef_next(def);
    }

    return 0;
}

static const char* base_name(const char* path) {
    const char* name = path;

    for (const char* cursor = path; *cursor != '\0'; ++cursor) {
        if (*cursor == '/')
            name = cursor + 1;
    }

    return name;
}

static int name_equal(const char* left, const char* right) {
    if (left == 0 || right == 0)
        return 0;

    if (ld_streq(left, right))
        return 1;

    return ld_streq(base_name(left), base_name(right));
}

static int module_named(const ld_module* module, const char* name) {
    if (module->name[0] != '\0' && name_equal(module->name, name))
        return 1;

    return module->soname != 0 && name_equal(module->soname, name);
}

static int find_loaded(const char* name) {
    for (int module = 0; module < g_module_count; ++module) {
        if (g_modules[module].used && module_named(&g_modules[module], name))
            return module;
    }

    return -1;
}

static int find_loaded_base(uint64_t base) {
    for (int module = 0; module < g_module_count; ++module) {
        if (g_modules[module].used && g_modules[module].base == base)
            return module;
    }

    return -1;
}

static int copy_bounded(char* out, const char* text) {
    unsigned long i = 0;

    if (text == 0)
        return -1;

    while (text[i] != '\0') {
        if (i + 1 >= LD_PATH_MAX)
            return -1;

        out[i] = text[i];

        ++i;
    }

    out[i] = '\0';

    return 0;
}

static void set_module_name(ld_module* module, const char* fallback) {
    const char* source =
        module->soname != 0 && module->soname[0] != '\0' ? module->soname : fallback;

    if (copy_bounded(module->name, source) != 0)
        module->name[0] = '\0';
}

/// The version name this module's symbol `index` requires, or null for an
/// unversioned (base) reference.  Version index 1 is the base version, which
/// every unversioned definition can satisfy.
static const char* reference_version_name(const ld_module* module, uint32_t index) {
    if (module->versym == 0 || module->verneed == 0 || index >= module->symbol_count)
        return 0;

    const uint16_t idx = module->versym[index] & 0x7fff;
    if (idx <= 1)
        return 0;

    const ld_verneed* need = module->verneed;

    for (uint32_t i = 0; need != 0; ++i) {
        const ld_vernaux* aux = verneed_aux(need);

        for (uint32_t a = 0; aux != 0 && a < need->vn_cnt; ++a) {
            if ((aux->vna_other & 0x7fff) == idx)
                return module->strtab + aux->vna_name;

            aux = vernaux_next(aux);
        }

        if (need->vn_next == 0 ||
            (module->verneednum != 0 && i + 1 >= module->verneednum))
            break;

        need = verneed_next(need);
    }

    return 0;
}

/// Resolve `name` referenced by `referrer` at `referrer_sym_index`.
///
/// An unversioned reference accepts the first unversioned, base-version or
/// non-hidden default definition.  A versioned reference accepts only a
/// definition exporting the same version name: it never binds to an
/// unversioned definition, and a different version keeps the search going.
/// The defining symbol is returned so callers can inspect its type (IFUNC)
/// and its value relative to the owner's base; TLS relocations need the
/// owner's block offset, not the referring module's.
static int find_symbol_in_scope(const ld_module* modules, int count,
                                const ld_module* referrer, uint32_t referrer_sym_index,
                                const char* name, int global_only, int exclude_module,
                                const ld_sym** symbol_out, const ld_module** owner_out) {
    const char* wanted = reference_version_name(referrer, referrer_sym_index);

    const int versioned = wanted != 0;

    for (int module = 0; module < count; ++module) {
        const ld_module* image = &modules[module];

        if (!image->used || module == exclude_module)
            continue;

        if (global_only) {
            if (!image->startup && !image->in_global)
                continue;
        }
        else if (!relocation_scope_allows(module)) {
            continue;
        }

        for (uint32_t index = 1; index < image->symbol_count; ++index) {
            const ld_sym* symbol = &image->symtab[index];

            if (symbol->st_shndx == 0)
                continue; /* undefined */

            if ((symbol->st_info >> 4) == 0)
                continue; /* STB_LOCAL */

            if (!ld_streq(image->strtab + symbol->st_name, name))
                continue;

            if (image->versym == 0) {
                if (versioned)
                    continue; /* never bind a versioned reference to an unversioned
                                 definition */
            }
            else {
                const uint16_t idx = image->versym[index] & 0x7fff;

                int hidden = 0;

                const char* definition = define_version_name(image, index, &hidden);

                if (idx == 0)
                    continue; /* local: not a usable definition */

                if (!versioned) {
                    if (idx > 1 && hidden)
                        continue; /* non-default definition */
                }
                else if (definition == 0 || !ld_streq(definition, wanted)) {
                    continue;
                }
            }

            *symbol_out = symbol;
            *owner_out  = image;

            return 0;
        }
    }

    return -1;
}

static int find_symbol(const ld_module* modules, int count, const ld_module* referrer,
                       uint32_t referrer_sym_index, const char* name,
                       const ld_sym** symbol_out, const ld_module** owner_out) {
    return find_symbol_in_scope(modules, count, referrer, referrer_sym_index, name, 0, -1,
                                symbol_out, owner_out);
}

/* A delayed startup PLT bind runs after dlopen may have added groups.  Match
 * the global scope used by dlsym(RTLD_DEFAULT): startup and RTLD_GLOBAL
 * modules in load order, excluding RTLD_LOCAL groups. */
static int find_symbol_global(const ld_module* modules, int count,
                              const ld_module* referrer, uint32_t referrer_sym_index,
                              const char* name, const ld_sym** symbol_out,
                              const ld_module** owner_out) {
    return find_symbol_in_scope(modules, count, referrer, referrer_sym_index, name, 1, -1,
                                symbol_out, owner_out);
}

/* IFUNC slots are filled in a second phase, once every image is relocated:
 * a resolver may call ordinary relocated functions, but not another IFUNC,
 * whose slot is still queued. */
typedef struct {
    uintptr_t* slot;
    uint64_t   resolver;
    int64_t    addend;
} ld_ifunc;

typedef uint64_t (*ld_ifunc_resolver)(void);

static ld_ifunc g_ifuncs[LD_MAX_IFUNCS];
static int      g_ifunc_count;

static int enqueue_ifunc(uintptr_t* slot, uint64_t resolver, int64_t addend) {
    if (g_ifunc_count == LD_MAX_IFUNCS)
        return -1;

    g_ifuncs[g_ifunc_count++] = (ld_ifunc){slot, resolver, addend};

    return 0;
}

/* Used by the lazy JUMP_SLOT resolver after startup.  The referrer and its
 * symbol index are passed through so a versioned reference binds the same
 * definition it would have at load time. */
static int bind_symbol(const ld_module* module, uint32_t index, uint64_t addend,
                       uint32_t type, uint64_t* out) {
    if (index == 0 || index >= module->symbol_count)
        return 2;

    const ld_sym*    symbol     = &module->symtab[index];
    const ld_sym*    definition = 0;
    const ld_module* owner      = 0;

    if (find_symbol_global(g_modules, g_module_count, module, index,
                           module->strtab + symbol->st_name, &definition, &owner) != 0) {
        /* STB_WEAK undefined references are allowed to resolve to zero. */
        if ((symbol->st_info >> 4) != 2)
            return 3;

        *out = type == LD_R_ABS ? addend : 0;

        return 0;
    }

    uint64_t value = owner->base + definition->st_value;

    if ((definition->st_info & 0xf) == LD_STT_GNU_IFUNC) {
        if (!load_range_valid(owner->phdr, owner->phnum, definition->st_value, 1, PF_X))
            return 4;

        value = ((ld_ifunc_resolver) (uintptr_t) value)();
    }

    *out = type == LD_R_ABS ? value + addend : value;

    return 0;
}

/* Every relocation write lands in a writable PT_LOAD of the image. */
static int relocation_target_valid(const ld_module* module, uint64_t offset,
                                   uint64_t size) {
    return load_range_valid(module->phdr, module->phnum, offset, size, PF_R | PF_W);
}

/* The PT_LOAD that maps the image-relative OFFSET, or null. */
static const ld_phdr* image_segment(const ld_phdr* phdr, uint32_t phnum,
                                    uint64_t offset) {
    for (uint32_t i = 0; i < phnum; ++i) {
        const ld_phdr* ph = &phdr[i];

        if (ph->p_type != PT_LOAD || offset < ph->p_vaddr ||
            offset - ph->p_vaddr >= ph->p_memsz)
            continue;

        return ph;
    }

    return 0;
}

/* Whether a RELATIVE slot already holds its biased value.  A link-time addend
   is below vaddr_end, so when the load base is at or above the image end the
   two possible values cannot overlap and the window test is exact.  A base
   below the image size (a PIE loaded under its own span) makes it ambiguous,
   and an ELF32 REL slot must then be biased unconditionally: its addend lives
   in the slot, so there is no independent value to compare against.  PowerPC
   ELF32 is the exception that uses RELA: its addend is explicit, so comparing
   the slot with base + addend is exact. */
static int relative_slot_applied(uint64_t base, uint64_t vaddr_end, const ld_reloc* entry,
                                 const uintptr_t* slot) {
#if UINTPTR_MAX == UINT64_MAX
    (void) entry;

    const uint64_t raw = (uint64_t) *slot;

#if LD_REL_IN_FIELD
    /* Rel-in-field ports also bias 64 KiB anchor bases, which can sit just
     * above vaddr_end: an anchor for a link-time address s is
     * (s + 0x8000) & ~0xffff, so the biased window has to reach
     * align_up(vaddr_end) + 0x8000.  On these ports the load base is far
     * above the image, so no link-time value can fall in that window. */
    const uint64_t biased_end = ((vaddr_end + 0xffff) & ~(uint64_t) 0xffff) + 0x8000;

    return raw >= base && raw - base < biased_end;
#else
    return raw >= base && raw - base < vaddr_end;
#endif
#elif defined(__powerpc__)
    (void) vaddr_end;

    return *slot == (uintptr_t) (base + ld_reloc_addend(entry, slot));
#else
    (void) entry;

    const uint64_t raw = (uint64_t) *slot;

    return base >= vaddr_end && raw >= base && raw - base < vaddr_end;
#endif
}

/* Bias one RELATIVE slot.  The target must belong to a readable PT_LOAD of
   the image.  A target inside PT_GNU_RELRO is made writable first: a kernel
   or an earlier loader pass may already have protected it, and an ELF32 REL
   addend lives in the slot, so the write cannot be deferred.  Anything else
   that is not writable (executable text, rodata) is left alone rather than
   patched through a temporary mapping: a RELATIVE entry never legitimately
   points there. */
static void relocate_relative_slot(uint64_t base, uint64_t vaddr_end, const ld_phdr* phdr,
                                   uint32_t phnum, uint64_t relro_start,
                                   uint64_t relro_end, const ld_reloc* entry) {
    if (entry->r_offset > UINT64_MAX - base)
        return;

    if (entry->r_offset > vaddr_end || vaddr_end - entry->r_offset < sizeof(uintptr_t))
        return;

    const ld_phdr* segment = image_segment(phdr, phnum, entry->r_offset);

    if (segment == 0 || (segment->p_flags & PF_R) == 0)
        return;

    uintptr_t* slot = (uintptr_t*) (uintptr_t) (base + entry->r_offset);

    if (relative_slot_applied(base, vaddr_end, entry, slot))
        return;

    const uint64_t address = base + entry->r_offset;

    if (address > UINT64_MAX - sizeof(uintptr_t))
        return;

    if (relro_end > relro_start && address >= relro_start && address < relro_end) {
        const uint64_t page_size = 4096;
        const uint64_t page      = address & ~(page_size - 1);

        if (address > UINT64_MAX - sizeof(uintptr_t) - (page_size - 1))
            return;

        const uint64_t end =
            (address + sizeof(uintptr_t) + page_size - 1) & ~(page_size - 1);

        // Left writable on purpose: apply_relro() re-applies the final
        // RELRO protection after all relocations, IFUNC and TLS work.
        if (astia_mprotect((void*) (uintptr_t) page, end - page,
                           PROT_READ | PROT_WRITE) != 0)
            return;
    }
    else if ((segment->p_flags & PF_W) == 0) {
        return;
    }

    *slot = (uintptr_t) (base + ld_reloc_addend(entry, slot));
}

static void apply_relative_range(uint64_t base, uint64_t vaddr_end, const ld_phdr* phdr,
                                 uint32_t phnum, uint64_t relro_start, uint64_t relro_end,
                                 const ld_reloc* rel, uint64_t bytes) {
    if (rel == 0 || vaddr_end == 0 || bytes < sizeof(ld_reloc))
        return;

    const uint64_t entries = bytes / sizeof(ld_reloc);

    for (uint64_t i = 0; i < entries; ++i) {
        const ld_reloc* entry = &rel[i];

        if (LD_R_TYPE(entry->r_info) != LD_R_RELATIVE)
            continue;

        relocate_relative_slot(base, vaddr_end, phdr, phnum, relro_start, relro_end,
                               entry);
    }
}

/* The kernel's PROT_* bits from an ELF segment's PF_* flags.  The two
   vocabularies deliberately use different bit orders. */
static uint32_t protection_from_flags(uint32_t flags) {
    uint32_t protection = PROT_READ;

    if ((flags & PF_W) != 0)
        protection |= PROT_WRITE;

    if ((flags & PF_X) != 0)
        protection |= PROT_EXEC;

    return protection;
}

/* A TEXTREL image patches its own read-only text.  Locate the PT_LOAD that
   holds [offset, offset+size), make the covering pages writable and report
   the slot to patch, the page range and the protection to restore. */
static int text_patch_begin(const ld_module* module, uint64_t offset, uint64_t size,
                            uintptr_t** slot, uint64_t* page, uint64_t* length,
                            uint32_t* restore) {
    if (offset > UINT64_MAX - module->base)
        return -1;

    const uint64_t address = module->base + offset;

    for (uint32_t i = 0; i < module->phnum; ++i) {
        const ld_phdr* ph = &module->phdr[i];

        if (ph->p_type != PT_LOAD || address < module->base + ph->p_vaddr)
            continue;

        const uint64_t within = address - (module->base + ph->p_vaddr);

        if (within >= ph->p_memsz)
            continue;

        /* Writable targets are the normal path; only readable non-writable
           text needs the temporary mapping. */
        if ((ph->p_flags & PF_W) != 0 || (ph->p_flags & PF_R) == 0 ||
            size > ph->p_memsz - within)
            return -1;

        const uint64_t page_size = 4096;
        const uint64_t start     = address & ~(page_size - 1);
        const uint64_t end       = (address + size + page_size - 1) & ~(page_size - 1);

        *slot    = (uintptr_t*) (uintptr_t) address;
        *page    = start;
        *length  = end - start;
        *restore = protection_from_flags(ph->p_flags);

        return astia_mprotect((void*) (uintptr_t) start, end - start,
                              PROT_READ | PROT_WRITE) == 0
                   ? 0
                   : -1;
    }

    return -1;
}

/* Apply one text relocation with the page writable only for the store, then
   restore the segment's protection.  A failure to restore is an error: the
   text must never stay writable. */
static int apply_text_relocation(const ld_module* module, const ld_reloc* entry) {
    uintptr_t* slot    = 0;
    uint64_t   page    = 0;
    uint64_t   length  = 0;
    uint32_t   restore = 0;

    if (text_patch_begin(module, entry->r_offset, sizeof(uintptr_t), &slot, &page,
                         &length, &restore) != 0)
        return 2;

    uint64_t value = 0;

    const int status = bind_symbol(module, LD_R_SYM(entry->r_info),
                                   ld_reloc_addend(entry, slot), LD_R_ABS, &value);

    if (status == 0)
        *slot = (uintptr_t) value;

    if (astia_mprotect((void*) (uintptr_t) page, length, restore) != 0)
        return 2;

    return status;
}

static int apply_rela(const ld_module* module, const ld_reloc* rela, uint64_t bytes,
                      int skip_jump_slots, uint64_t* pending) {
    if (rela == 0 || bytes == 0)
        return 0;

    const uint64_t entries = bytes / sizeof(ld_reloc);

    for (uint64_t i = 0; i < entries; ++i) {
        const ld_reloc* entry = &rela[i];
        const uint32_t  type  = LD_R_TYPE(entry->r_info);
        const uint32_t  index = LD_R_SYM(entry->r_info);

        if (type == LD_R_NONE)
            continue;

        uintptr_t* where = 0;

        if (type != LD_R_COPY && type != LD_R_RELATIVE) {
            const uint64_t write_size =
                type == LD_R_TPOFF32 ? sizeof(int32_t) : sizeof(uintptr_t);

            if (!relocation_target_valid(module, entry->r_offset, write_size)) {
                /* R_386_32/R_X86_64_64 against read-only text: patch it with
                   the page temporarily writable instead of refusing. */
                if (type == LD_R_ABS) {
                    const int text = apply_text_relocation(module, entry);
                    if (text != 0)
                        return text;

                    continue;
                }

                return 2;
            }

            where = (uintptr_t*) (uintptr_t) (module->base + entry->r_offset);
        }

        /* REL stores its addend at the target word; RELA in the entry. */
        const int64_t addend =
            where != 0 ? (int64_t) ld_reloc_addend(entry, where) : (int64_t) 0;

        if (type == LD_R_JUMP_SLOT && skip_jump_slots) {
            /* GNU ld leaves the link-time PLT stub address in the slot and
               emits no RELATIVE for it.  A PLT stub lives in the executable
               segment, so that range distinguishes an already-relocated slot
               from an unrelocated link-time address. */
            const uint64_t slot = (uint64_t) *where;

            if (slot != 0 && module->text_end > module->text_start) {
                const int biased = slot >= module->text_start && slot < module->text_end;
                int       raw_in_text = 0;

                if (slot <= UINT64_MAX - module->base) {
                    const uint64_t raw = slot + module->base;

                    raw_in_text = raw >= module->text_start && raw < module->text_end;
                }

                if (!biased && raw_in_text)
                    *where = slot + module->base;
            }

            if (pending != 0)
                ++*pending;

            continue;
        }

        if (type == LD_R_RELATIVE) {
            // The kernel applies the exec payload's RELATIVE entries (both
            // DT_RELA and DT_REL) before the interpreter runs, so they must
            // not be biased again here: on ELF32 the slot's addend is the
            // only value, and relative_slot_applied cannot tell an applied
            // slot from an addend when the load base sits below the image
            // end (a PIE loaded low, as on ARMv7).  Images the kernel did
            // not map (dlopen groups) still get their RELATIVE entries
            // here; the slot can sit in PT_GNU_RELRO, which an earlier pass
            // may have protected already, so the write goes through the
            // RELRO-aware path rather than a bare store.
            if (module->kernel_relocated)
                continue;

            if (module->vaddr_end == 0 ||
                !load_range_valid(module->phdr, module->phnum, entry->r_offset,
                                  sizeof(uintptr_t), PF_R))
                return 2;

            relocate_relative_slot(module->base, module->vaddr_end, module->phdr,
                                   module->phnum, module->relro_start,
                                   module->relro_start + module->relro_size, entry);

            continue;
        }

#if defined(__powerpc__)
        const int is_irelative = type == LD_R_IRELATIVE || type == LD_R_JMP_IREL;
#else
        const int is_irelative = type == LD_R_IRELATIVE;
#endif

        if (is_irelative) {
            // The addend is the resolver's address relative to the image base;
            // the result is written in the second phase.
            if (addend < 0 || !load_range_valid(module->phdr, module->phnum,
                                                (uint64_t) addend, 1, PF_X))
                return 2;

            if (enqueue_ifunc(where, module->base + (uint64_t) addend, 0) != 0)
                astia_exit(149);

            continue;
        }

        if (type == LD_R_TPOFF64 || type == LD_R_TPOFF32) {
            // *where = defining_module->tls_offset + sym->st_value + addend.
            // The offset of the variable inside its block lives in st_value,
            // and a cross-DSO reference must use the provider's block offset.
            int64_t       value = 0;
            const ld_sym* symbol =
                index != 0 && index < module->symbol_count ? &module->symtab[index] : 0;
            if (symbol == 0) {
                value = module->tls_offset + addend;
            }
            else if (symbol->st_shndx != 0) {
                value = module->tls_offset + (int64_t) symbol->st_value + addend;
            }
            else {
                const ld_sym*    definition = 0;
                const ld_module* def_owner  = 0;

                if (find_symbol(g_modules, g_module_count, module, index,
                                module->strtab + symbol->st_name, &definition,
                                &def_owner) != 0) {
                    if ((symbol->st_info >> 4) != 2)
                        return 3;
                }
                else {
                    value =
                        def_owner->tls_offset + (int64_t) definition->st_value + addend;
                }
            }

            if (type == LD_R_TPOFF64)
                *where = (uintptr_t) value;
            else
                *(int32_t*) where = (int32_t) value;

            continue;
        }

        if (type == LD_R_DTPMOD64 || type == LD_R_DTPOFF64) {
            // Global-dynamic TLS: the GOT pair carries the defining module's
            // DTV slot and the variable's offset inside that module's block.
            // A default-visible definition is preemptible, so load order (not
            // the referring module) decides which definition wins.
            uint32_t      id     = 0;
            int64_t       offset = 0;
            const ld_sym* symbol =
                index != 0 && index < module->symbol_count ? &module->symtab[index] : 0;

            if (symbol == 0) {
                id     = module->id;
                offset = addend;
            }
            else if ((symbol->st_other & 3) != 0) {
                id     = module->id;
                offset = (int64_t) symbol->st_value + addend;
            }
            else {
                const ld_module* owner      = module;
                const ld_sym*    definition = 0;

                if (find_symbol(g_modules, g_module_count, module, index,
                                module->strtab + symbol->st_name, &definition,
                                &owner) != 0) {
                    if ((symbol->st_info >> 4) != 2)
                        return 3;

                    offset = addend;
                }
                else {
                    id     = owner->id;
                    offset = (int64_t) definition->st_value + addend;
                }
            }

            *where = type == LD_R_DTPMOD64 ? (uint64_t) id : (uint64_t) offset;

            continue;
        }

        if (type == LD_R_COPY) {
            // A COPY relocation's target is the executable's own definition;
            // find the provider after excluding that placeholder, then copy
            // the initial bytes into the executable's storage.  Later lookups
            // see the executable's definition first, so the copy is canonical.
            if (index == 0 || index >= module->symbol_count)
                return 2;

            const ld_sym* symbol = &module->symtab[index];

            if (!relocation_target_valid(module, entry->r_offset, symbol->st_size))
                return 2;

            const ld_sym*    definition = 0;
            const ld_module* owner      = 0;

            const int self = (int) (module - g_modules);

            if (find_symbol_in_scope(g_modules, g_module_count, module, index,
                                     module->strtab + symbol->st_name, 0, self,
                                     &definition, &owner) != 0) {
                if ((symbol->st_info >> 4) != 2)
                    return 3;

                continue; /* weak copy: leave the zero-filled storage */
            }

            if (definition->st_size < symbol->st_size)
                return 2;

            if (symbol->st_size != 0) {
                if (!load_range_valid(owner->phdr, owner->phnum, definition->st_value,
                                      symbol->st_size, PF_R) ||
                    owner->base > UINT64_MAX - definition->st_value)
                    return 2;

                uint8_t* target = (uint8_t*) (uintptr_t) (module->base + entry->r_offset);
                const uint8_t* source =
                    (const uint8_t*) (uintptr_t) (owner->base + definition->st_value);

                for (uint64_t byte = 0; byte < symbol->st_size; ++byte) {
                    target[byte] = source[byte];
                }
            }

            continue;
        }

        if (type != LD_R_GLOB_DAT && type != LD_R_JUMP_SLOT && type != LD_R_ABS)
            return 1;

        if (index == 0 || index >= module->symbol_count)
            return 2;

        const ld_sym*    symbol     = &module->symtab[index];
        const ld_sym*    definition = 0;
        const ld_module* owner      = 0;

        if (find_symbol(g_modules, g_module_count, module, index,
                        module->strtab + symbol->st_name, &definition, &owner) != 0) {
            /* STB_WEAK undefined references are allowed to resolve to zero. */
            if ((symbol->st_info >> 4) != 2)
                return 3;

            *where = type == LD_R_ABS ? (uintptr_t) addend : 0;

            continue;
        }

        if ((definition->st_info & 0xf) == LD_STT_GNU_IFUNC) {
            // The definition's value is its resolver.  Queue it so the slot
            // receives the resolver's result instead.
            const int64_t ifunc_addend = type == LD_R_ABS ? addend : 0;

            if (!load_range_valid(owner->phdr, owner->phnum, definition->st_value, 1,
                                  PF_X))
                return 2;

            if (enqueue_ifunc(where, owner->base + definition->st_value, ifunc_addend) !=
                0)
                astia_exit(149);

            continue;
        }

        const uint64_t value = owner->base + definition->st_value;

        *where = type == LD_R_ABS ? (uintptr_t) (value + (uint64_t) addend)
                                  : (uintptr_t) value;
    }

    return 0;
}

/* PLT0 pushes GOT[1] (the module pointer) and the entry's .rela.plt index,
 * then jumps to GOT[2].  The trampoline hands those to this function.
 *
 * Two threads may race the same first call and both enter here; the slot
 * write is idempotent, so the second entry simply observes the patched value.
 * The counter therefore tracks patched slots, not resolver entries. */
__attribute__((visibility("hidden"))) uint64_t ld_lazy_resolve(ld_module* module,
                                                               uint64_t   index) {
    if (module == 0)
        astia_exit(140); /* no link map: the trampoline was entered wrongly */

    if (index >= module->pltrel_count)
        astia_exit(142); /* .rela.plt index out of range */

    const ld_reloc* entry  = &module->jmprel[index];
    const uint32_t  type   = LD_R_TYPE(entry->r_info);
    const uint32_t  symbol = LD_R_SYM(entry->r_info);

    if (type != LD_R_JUMP_SLOT)
        astia_exit(147); /* a lazy PLT slot must be a JUMP_SLOT */

    if (!relocation_target_valid(module, entry->r_offset, sizeof(uint64_t)) ||
        symbol == 0 || symbol >= module->symbol_count)
        astia_exit(142); /* corrupt relocation: do not write outside the image */

    uint64_t value = 0;

    if (bind_symbol(module, symbol, 0, type, &value) != 0)
        astia_exit(148); /* unresolved symbol: the caller cannot recover */

    uint64_t* const slot = (uint64_t*) (uintptr_t) (module->base + entry->r_offset);

    /* Not signal-reentrant: a handler that lazily binds here would spin. */
    while (__atomic_exchange_n(&g_lazy_lock, 1, __ATOMIC_ACQUIRE) != 0) {
#if defined(__aarch64__) || defined(__arm__)
        __asm__ volatile("yield");
#elif defined(__sparc__) || defined(__mips__)
        __asm__ volatile("nop");
#elif defined(__powerpc__)
        __asm__ volatile("or 1, 1, 1");
#else
        __asm__ volatile("pause");
#endif
    }

    if (*slot == value) {
        __atomic_store_n(&g_lazy_lock, 0, __ATOMIC_RELEASE);

        return value;
    }

    *slot = value;

    if (module->pending_plt > 0)
        --module->pending_plt;

    ++g_lazy_bindings;

    __atomic_store_n(&g_lazy_lock, 0, __ATOMIC_RELEASE);

    return value;
}

/* Observability for the boot fixture: how many PLT slots the lazy resolver
 * has bound in this process. */
__attribute__((visibility("default"))) uint64_t ld_lazy_bindings(void) {
    return g_lazy_bindings;
}

static void setup_lazy_binding(ld_module* module, int index, uint64_t pending) {
    if (module->pltgot == 0)
        astia_exit(128); /* DT_JMPREL without DT_PLTGOT */

    module->pending_plt = pending;
    module->pltgot[1]   = (uint64_t) (uintptr_t) &g_modules[index];
    module->pltgot[2]   = (uint64_t) (uintptr_t) &ld_lazy_resolve_entry;
}

/* Lay the shared objects' PT_TLS blocks out downward from the payload's
 * block, so every thread pointer keeps its negative offsets.  The kernel
 * zeroed the arena; only the initialized bytes are copied, after the
 * relocations so template pointers are already relocated. */
static int layout_tls(ld_module* modules, int count, uint64_t tls_base, uint64_t tls_tp,
                      uint64_t tls_limit) {
    if (tls_tp == 0 || tls_base == 0)
        return -1;

    // The payload's own TLS sits immediately below TP; the reserve extends
    // further down, so module 0's block starts at the reserve bottom.
    modules[0].tls_offset = (int64_t) (tls_base - tls_tp);
    modules[0].tls_static = modules[0].tls_memsz != 0;

    uint64_t cursor = tls_base;

    for (int module = 1; module < count; ++module) {
        ld_module* image = &modules[module];

        if (image->tls_memsz == 0)
            continue;

        uint64_t align = image->tls_align != 0 ? image->tls_align : 1;

        if (align & (align - 1))
            return -1;

        if (tls_limit > UINT64_MAX - image->tls_memsz ||
            cursor < tls_limit + image->tls_memsz)
            return -1;

        const uint64_t block = cursor - image->tls_memsz;

        if (block < align - 1)
            return -1;

        cursor = block & ~(align - 1);
        if (cursor < tls_limit)
            return -1;

        image->tls_offset = (int64_t) (cursor - tls_tp);
        image->tls_static = 1;
    }

    return 0;
}

static void copy_tls_templates(const ld_module* modules, int count, uint64_t tls_tp) {
    for (int module = 1; module < count; ++module) {
        const ld_module* image = &modules[module];

        if (!image->tls_static || image->tls_memsz == 0 || image->tls_filesz == 0)
            continue;

        uint8_t* destination =
            (uint8_t*) (uintptr_t) (tls_tp + (uint64_t) image->tls_offset);
        const uint8_t* source = (const uint8_t*) (uintptr_t) image->tls_vaddr;

        for (uint64_t i = 0; i < image->tls_filesz; ++i) {
            destination[i] = source[i];
        }
    }
}

/* Phase two of IFUNC resolution: every image is relocated, so a resolver may
 * call ordinary relocated code.  It must not call another IFUNC, whose slot
 * is still unpatched; that chain needs the lazy thunk from #163.  The slots
 * must hold the resolver's result before DT_INIT runs.
 *
 * A resolver is user code and may call back into the loader, so take the
 * queue first: a nested frame owns the entries it enqueues. */
static void resolve_ifuncs(void) {
    const int count = g_ifunc_count;

    g_ifunc_count = 0;

    for (int i = 0; i < count; ++i) {
        const ld_ifunc*   entry    = &g_ifuncs[i];
        ld_ifunc_resolver resolver = (ld_ifunc_resolver) (uintptr_t) entry->resolver;

        *entry->slot = resolver() + (uint64_t) entry->addend;
    }
}

static void run_module_initializer(const ld_module* image, int argc, char** argv,
                                   char** envp) {
    if (image->init != 0)
        ((void (*)(int, char**, char**))(uintptr_t) image->init)(argc, argv, envp);

    if (image->init_array == 0)
        return;

    const uint64_t entries = image->init_array_size / sizeof(uint64_t);

    for (uint64_t i = 0; i < entries; ++i) {
        uint64_t function = image->init_array[i];
        if (function != 0)
            ((void (*)(int, char**, char**))(uintptr_t) function)(argc, argv, envp);
    }
}

static void run_module_finalizer(ld_module* image) {
    if (image->finalized)
        return;

    image->finalized = 1;

    if (image->fini_array != 0) {
        const uint64_t entries = image->fini_array_size / sizeof(uint64_t);

        for (uint64_t i = entries; i > 0; --i) {
            uint64_t function = image->fini_array[i - 1];
            if (function != 0)
                ((void (*)(void))(uintptr_t) function)();
        }
    }

    if (image->fini != 0)
        ((void (*)(void))(uintptr_t) image->fini)();
}

/* Make each module's PT_GNU_RELRO range read-only.  Runs after every
 * relocation, after the IFUNC resolvers have filled their (RELRO) slots, and
 * after the TLS templates are copied (both write through these pages) and
 * before constructors, which must never need to.  The range is page-granular
 * by contract: round the start down and the end up, because mprotect
 * protects whole pages and rejects a misaligned base.
 *
 * Under partial RELRO `.data.rel.ro` and `.got` are inside the segment; only
 * the lazy PLT slots (`.got.plt`) stay writable.  `-z now` alone does not
 * move them in: full RELRO is the `-z relro -z now` combination that places
 * `.got.plt` inside PT_GNU_RELRO, and then it is protected here too (v1 binds
 * eagerly, so nothing patches it later).
 *
 * module_init has already validated each interval; a sum that still wraps
 * means the absolute range is broken, so fail closed instead of skipping.
 */
static void apply_module_relro(const ld_module* image) {
    if (image->relro_size == 0)
        return;

    const uint64_t sum = image->relro_start + image->relro_size;

    if (sum < image->relro_start || sum > UINT64_MAX - 4095)
        astia_exit(152);

    const uint64_t start = image->relro_start & ~(uint64_t) 4095;
    const uint64_t end   = (sum + 4095) & ~(uint64_t) 4095;

    if (end > start &&
        astia_mprotect((void*) (uintptr_t) start, end - start, PROT_READ) < 0)
        astia_exit(152);
}

static void apply_relro(const ld_module* modules, int count) {
    for (int module = 0; module < count; ++module) {
        apply_module_relro(&modules[module]);
    }
}

static void apply_relro_added(const int* added, int count) {
    for (int i = 0; i < count; ++i) {
        apply_module_relro(&g_modules[added[i]]);
    }
}

/* Per-thread DTV registry.  Threads are bounded by the kernel, so a fixed
 * table keyed by the thread pointer is enough; entries are never retired
 * (thread-exit cleanup is not implemented). */
#define LD_MAX_THREADS 16

typedef struct {
    uint64_t tp;
    uint64_t raw[LD_MAX_MODULES + 1];
    uint64_t block[LD_MAX_MODULES + 1];
    uint64_t size[LD_MAX_MODULES + 1];
} ld_dtv;

typedef struct {
    uintptr_t module;
    uintptr_t offset;
} ld_tls_index;

static ld_dtv   g_dtvs[LD_MAX_THREADS];
static uint32_t g_dtv_count;

static uint64_t ld_thread_pointer(void) {
    uint64_t tp;

#if defined(__aarch64__)
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp) : : "memory");
#elif defined(__sparc__)
    /* Variant I: the thread pointer lives in %g7.  Read it as 32 bits and
     * zero-extend, the upper half of the 64-bit value is not meaningful. */
    uint32_t tp32;

    __asm__ volatile("mov %%g7, %0" : "=r"(tp32) : : "memory");

    tp = tp32;
#elif defined(__arm__)
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp) : : "memory");
#elif defined(__mips64) || defined(__mips64__)
    /* Variant I: the thread pointer is the UserLocal coprocessor register.
     * N64 keeps the full 64-bit value; only the 32-bit ports are limited to
     * the low word. */
    __asm__ volatile(".set push\n\t.set mips64r2\n\trdhwr %0, $29\n\t.set pop"
                     : "=r"(tp)
                     :
                     : "memory");
#elif defined(__mips__)
    /* Variant I: the thread pointer is the UserLocal coprocessor register. */
    __asm__ volatile(".set push\n\t.set mips32r2\n\trdhwr %0, $29\n\t.set pop"
                     : "=r"(tp)
                     :
                     : "memory");
#elif defined(__i386__)
    __asm__ volatile("movl %%gs:0, %0" : "=r"(tp) : : "memory");
#elif defined(__powerpc__)
    __asm__ volatile("mr %0, 13" : "=r"(tp) : : "memory");
#else
    __asm__ volatile("movq %%fs:0, %0" : "=r"(tp) : : "memory");
#endif

    return tp;
}

/* Entries are claimed lock-free with a CAS on the thread-pointer key, so a
 * fork never inherits a held lock: the child's forking thread already has a
 * valid entry.  Claiming publishes only the key, so a signal re-entering the
 * loader finds either no entry (claims another; harmless) or a usable one. */
static ld_dtv* dtv_for_current_thread(void) {
    const uint64_t tp = ld_thread_pointer();

    for (;;) {
        for (uint32_t i = 0; i < LD_MAX_THREADS; ++i) {
            if (__atomic_load_n(&g_dtvs[i].tp, __ATOMIC_ACQUIRE) == tp)
                return &g_dtvs[i];
        }

        int full = 1;

        for (uint32_t i = 0; i < LD_MAX_THREADS; ++i) {
            const uint64_t observed = __atomic_load_n(&g_dtvs[i].tp, __ATOMIC_ACQUIRE);
            if (observed == tp)
                return &g_dtvs[i];

            if (observed != 0)
                continue;

            full = 0;

            uint64_t expected = 0;

            if (__atomic_compare_exchange_n(&g_dtvs[i].tp, &expected, tp, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                __atomic_fetch_add(&g_dtv_count, 1, __ATOMIC_RELAXED);

                return &g_dtvs[i];
            }

            if (expected == tp)
                return &g_dtvs[i];

            break;
        }

        if (full)
            astia_exit(150);
    }
}

__attribute__((visibility("default"))) void* __tls_get_addr(const ld_tls_index* index) {
    if (index == 0 || index->module == 0 || index->module > LD_MAX_MODULES)
        return 0;

    ld_dtv* dtv = dtv_for_current_thread();

    if (index->module > (uintptr_t) g_module_count)
        return 0;

    const uint64_t   id    = index->module;
    const ld_module* image = &g_modules[id - 1];

    if (image->tls_memsz == 0)
        return 0;

    /* Static blocks are computed from the thread pointer and immutable
     * metadata, so this path has no initialisation window. */
    if (image->tls_static)
        return (void*) (uintptr_t) (dtv->tp + (uint64_t) image->tls_offset +
                                    index->offset);

    uint64_t block = __atomic_load_n(&dtv->block[id], __ATOMIC_ACQUIRE);
    if (block != 0)
        return (void*) (uintptr_t) (block + index->offset);

    const uint64_t align   = image->tls_align > 16 ? image->tls_align : 16;
    const uint64_t size    = (image->tls_memsz + 15) & ~(uint64_t) 15;
    const uint64_t reserve = size + align;

    const long mapped = astia_mmap(0, reserve, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (mapped <= 0)
        return 0;

    const uint64_t aligned = ((uint64_t) mapped + align - 1) & ~(align - 1);

    if (image->tls_filesz != 0)
        memcpy((void*) (uintptr_t) aligned, (const void*) (uintptr_t) image->tls_vaddr,
               image->tls_filesz);

    uint64_t expected = 0;

    if (!__atomic_compare_exchange_n(&dtv->block[id], &expected, aligned, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        (void) astia_munmap((void*) (uintptr_t) mapped, reserve);

        return expected != 0 ? (void*) (uintptr_t) (expected + index->offset) : 0;
    }

    dtv->raw[id]  = (uint64_t) mapped;
    dtv->size[id] = reserve;

    return (void*) (uintptr_t) (aligned + index->offset);
}

#if defined(__i386__)
/* The i386 psABI has two resolver entry points.  __tls_get_addr takes the
 * tls_index pointer as an ordinary stack argument; the GNU-regparm variant
 * LLVM emits for global-dynamic accesses, ___tls_get_addr (three
 * underscores), passes it in %eax.  Both must resolve the same index, so
 * forward to the canonical implementation.  Only compiler-generated calls
 * use this symbol - hand-written C must call __tls_get_addr. */
__attribute__((regparm(1))) void* ___tls_get_addr(const ld_tls_index* index);

__attribute__((visibility("default"))) void* ___tls_get_addr(const ld_tls_index* index) {
    return __tls_get_addr(index);
}
#endif

__attribute__((visibility("default"))) uint64_t ld_dtv_entries(void) {
    return __atomic_load_n(&g_dtv_count, __ATOMIC_ACQUIRE);
}

/* Run DT_INIT and DT_INIT_ARRAY.  Dependencies initialize before the
 * payload, so walk the breadth-first list backwards. */
static void run_initializers(const ld_module* modules, int count, int argc, char** argv,
                             char** envp) {
    for (int module = count - 1; module >= 0; --module) {
        const ld_module* image = &modules[module];

        if (!image->used || image->prelinked)
            continue;

        /* The payload's crt0 walks the executable's linker-defined
           .preinit/.init arrays itself; running them here as well would
           execute every constructor twice.  DT_INIT has no crt0 counterpart,
           so keep it for the payload. */
        if (module == 0) {
            if (image->init != 0)
                ((void (*)(int, char**, char**))(uintptr_t) image->init)(argc, argv,
                                                                         envp);

            continue;
        }

        run_module_initializer(image, argc, argv, envp);
    }
}

/* ------------------------------------------------------------------ */
/* Dynamic loading                                                     */
/* ------------------------------------------------------------------ */

static int build_path(char* out, const char* name) {
    static const char prefix[] = "/lib/";
    unsigned long     size     = sizeof(prefix) - 1;

    if (name == 0 || size + ld_strlen(name) + 1 > LD_PATH_MAX)
        return -1;

    for (unsigned long i = 0; i < size; ++i) {
        out[i] = prefix[i];
    }

    for (unsigned long i = 0;; ++i) {
        out[size + i] = name[i];

        if (name[i] == '\0')
            return 0;
    }
}

static int group_contains(const int* group, int count, int index) {
    for (int i = 0; i < count; ++i) {
        if (group[i] == index)
            return 1;
    }

    return 0;
}

static int group_add(int* group, int* count, int index) {
    if (group_contains(group, *count, index))
        return 0;

    if (*count == LD_MAX_MODULES)
        return -1;

    group[(*count)++] = index;

    return 0;
}

static int load_module(const char* name, int flags, int* out, int* is_new) {
    const int existing = find_loaded(name);
    if (existing >= 0) {
        *out    = existing;
        *is_new = 0;

        return 0;
    }

    char path[LD_PATH_MAX];

    if (name[0] == '/') {
        if (copy_bounded(path, name) != 0) {
            set_error("dlopen: path too long");

            return -1;
        }
    }
    else if (build_path(path, name) != 0) {
        set_error("dlopen: path too long");

        return -1;
    }

    const long fd = ld_open(path);
    if (fd < 0) {
        set_error_path("dlopen: cannot open ", path);

        return -1;
    }

    astia_dl_info info = {0};

    const long mapped = astia_dlmap((int32_t) fd, 0, &info);

    ld_close(fd);

    /* The load bias is a high user address on some ports (0xffffffc0...
       on riscv64) and reads back as a negative long, so only the small
       negative errno range is a failure; success fills info.base. */
    if (info.base == 0 && mapped < 0 && mapped > -4096) {
        set_error_path("dlopen: cannot map ", path);

        return -1;
    }

    const int by_base = find_loaded_base((uint64_t) mapped);
    if (by_base >= 0) {
        /* The registry already owns this image; drop the extra kernel
           binding dlmap just added. */
        (void) astia_dlunmap((uint64_t) mapped);

        *out    = by_base;
        *is_new = 0;

        return 0;
    }

    if (g_module_count == LD_MAX_MODULES) {
        (void) astia_dlunmap((uint64_t) mapped);
        set_error("dlopen: module limit reached");

        return -1;
    }

    ld_module* module = &g_modules[g_module_count];

    if (module_init(module, (uint64_t) mapped, (const ld_phdr*) (uintptr_t) info.phdr,
                    info.phnum) != 0) {
        (void) astia_dlunmap((uint64_t) mapped);
        set_error_path("dlopen: not a loadable image ", path);

        return -1;
    }

    /* Dynamic TLS needs a DTV registry that this loader does not have. */
    if (module->tls_memsz != 0) {
        (void) astia_dlunmap((uint64_t) mapped);
        set_error_path("dlopen: module uses TLS; needs global-dynamic TLS support ",
                       path);

        return -1;
    }

    module_activate(module);

    module->dynamic   = 1;
    module->nodelete  = (flags & RTLD_NODELETE) != 0;
    module->in_global = (flags & RTLD_GLOBAL) != 0;
    module->refcount  = 0;
    module->span      = info.span;
    module->phdr      = (const ld_phdr*) (uintptr_t) info.phdr;
    module->phnum     = info.phnum;

    set_module_name(module, path);

    g_modules[g_module_count].id = (uint32_t) (g_module_count + 1);
    *out                         = g_module_count++;
    *is_new                      = 1;

    return 0;
}

static int closure_visit(int index, int flags, int* group, int* count, int* added,
                         int* added_count, unsigned char* state) {
    if (state[index] == 2)
        return 0;

    if (state[index] == 1)
        return 0; /* dependency cycle: keep the order already in progress */

    state[index] = 1;

    const ld_module* module = &g_modules[index];

    for (uint64_t dynamic_index = 0;; ++dynamic_index) {
        const ld_dyn* entry = dynamic_entry(module, dynamic_index);
        if (entry == 0)
            break;

        if (entry->d_tag != DT_NEEDED)
            continue;

        const char* needed = module->strtab + entry->d_val;

        int dep = find_loaded(needed);

        if (dep < 0) {
            int is_new = 0;

            if (load_module(needed, flags, &dep, &is_new) != 0)
                return -1;

            if (is_new)
                added[(*added_count)++] = dep;
        }

        if (closure_visit(dep, flags, group, count, added, added_count, state) != 0)
            return -1;
    }

    state[index] = 2;

    if (group_add(group, count, index) != 0) {
        set_error("dlopen: dependency graph too large");

        return -1;
    }

    return 0;
}

static int load_closure(int index, int flags, int* group, int* count, int* added,
                        int* added_count) {
    unsigned char state[LD_MAX_MODULES] = {0};

    return closure_visit(index, flags, group, count, added, added_count, state);
}

static void discard_added(const int* added, int count) {
    for (int i = count - 1; i >= 0; --i) {
        ld_module* module = &g_modules[added[i]];

        if (!module->used || !module->dynamic)
            continue;

        (void) astia_dlunmap(module->base);

        module_retire(module);
    }
}

static void begin_relocation_scope(const int* group, int count) {
    g_reloc_scope_count = 0;

    for (int module = 0; module < g_module_count; ++module) {
        const ld_module* image = &g_modules[module];

        if (!image->used)
            continue;

        if (image->startup || image->in_global || group_contains(group, count, module))
            g_reloc_scope[g_reloc_scope_count++] = module;
    }

    g_reloc_scope_active = 1;
}

static void end_relocation_scope(void) {
    g_reloc_scope_active = 0;
    g_reloc_scope_count  = 0;
}

static int relocate_added(const int* added, int count) {
    for (int i = 0; i < count; ++i) {
        ld_module* module = &g_modules[added[i]];

        if (!module->used || module->prelinked)
            continue;

        /* dlopen groups are eager-only: RTLD_LAZY is accepted but all
           relocations are applied now, before constructors and RELRO. */
        const int rela = apply_rela(module, module->rela, module->rela_size, 0, 0);
        if (rela != 0)
            return rela;

        const int plt = apply_rela(module, module->jmprel, module->pltrel_size, 0, 0);
        if (plt != 0)
            return plt;
    }

    return 0;
}

static void initialize_group(const int* group, int group_count, const int* added,
                             int added_count) {
    const uint32_t pinned = pin_enter(group, 0, group_count);

    for (int i = 0; i < group_count; ++i) {
        const int index = group[i];

        ld_module* module = &g_modules[index];

        if (!module->used)
            continue;

        if (module->finalized) {
            run_module_initializer(module, 0, 0, 0);

            module->finalized = 0;
            module->pending   = 0;

            continue;
        }

        if (!group_contains(added, added_count, index))
            continue;

        run_module_initializer(module, 0, 0, 0);
    }

    pin_leave(pinned);
}

static void* handle_value(int index) {
    return (void*) (uintptr_t) (index + 1);
}

static struct ld_handle* handle_from(void* handle) {
    const uintptr_t value = (uintptr_t) handle;

    if (value == 0 || value > LD_MAX_HANDLES)
        return 0;

    struct ld_handle* entry = &g_handles[value - 1];

    return entry->used ? entry : 0;
}

static int handle_reserve(void) {
    for (int i = 0; i < LD_MAX_HANDLES; ++i) {
        if (g_handles[i].used)
            continue;

        g_handles[i] = (struct ld_handle){.used = 1};

        return i;
    }

    return -1;
}

static void handle_release(int index) {
    if (index >= 0 && index < LD_MAX_HANDLES)
        g_handles[index] = (struct ld_handle){0};
}

static int module_referenced(int index) {
    const ld_module* target = &g_modules[index];

    for (int module = 0; module < g_module_count; ++module) {
        const ld_module* image = &g_modules[module];

        if (module == index || !image->used)
            continue;

        for (uint64_t dynamic_index = 0;; ++dynamic_index) {
            const ld_dyn* entry = dynamic_entry(image, dynamic_index);
            if (entry == 0)
                break;

            if (entry->d_tag == DT_NEEDED &&
                module_named(target, image->strtab + entry->d_val))
                return 1;
        }
    }

    return 0;
}

static int module_referenced_by_non_candidate(int index, const int* group, int count,
                                              const int* candidate) {
    const ld_module* target = &g_modules[index];

    for (int module = 0; module < g_module_count; ++module) {
        const ld_module* image = &g_modules[module];

        if (module == index || !image->used)
            continue;

        int image_is_candidate = 0;

        for (int i = 0; i < count; ++i) {
            if (group[i] == module && candidate[i]) {
                image_is_candidate = 1;

                break;
            }
        }

        if (image_is_candidate)
            continue;

        for (uint64_t dynamic_index = 0;; ++dynamic_index) {
            const ld_dyn* entry = dynamic_entry(image, dynamic_index);
            if (entry == 0)
                break;

            if (entry->d_tag == DT_NEEDED &&
                module_named(target, image->strtab + entry->d_val))
                return 1;
        }
    }

    return 0;
}

static int module_in_live_handle(int index) {
    for (int handle = 0; handle < LD_MAX_HANDLES; ++handle) {
        const struct ld_handle* entry = &g_handles[handle];

        if (!entry->used || entry->pending || entry->closing)
            continue;

        for (int dep = 0; dep < entry->ndeps; ++dep) {
            if (entry->deps[dep] == index)
                return 1;
        }
    }

    return 0;
}

static int unload_safe(const ld_module* module, uintptr_t return_address) {
    if (return_address >= module->base && return_address < module->base + module->span)
        return 0;

    /* libc owns the kernel dispositions and keeps user handlers in its own
       table, so a handler anywhere in 1..64 cannot be attributed to a module.
       Any installed handler therefore defers the unload. */
    for (int signal = 1; signal <= 64; ++signal) {
        astia_sigaction_t old = {0};

        if (astia_sigaction(signal, 0, &old) != 0)
            continue;

        if (old.handler != 0 && old.handler != 1)
            return 0;
    }

    return astia_thread_count() == 1;
}

static int lookup_symbol_value(const ld_module* module, const char* name,
                               uint64_t* value) {
    for (uint32_t index = 1; index < module->symbol_count; ++index) {
        const ld_sym* symbol = &module->symtab[index];

        if (symbol->st_shndx == 0)
            continue;

        const int binding = symbol->st_info >> 4;

        if (binding != 1 && binding != 2)
            continue;

        if (!ld_streq(module->strtab + symbol->st_name, name))
            continue;

        uint64_t address = module->base + symbol->st_value;

        if ((symbol->st_info & 0xf) == LD_STT_GNU_IFUNC) {
            if (!load_range_valid(module->phdr, module->phnum, symbol->st_value, 1, PF_X))
                return 0;

            address = ((uint64_t(*)(void))(uintptr_t) address)();
        }

        *value = address;

        return 1;
    }

    return 0;
}

static void* dlopen_impl(const char* file, int mode) {
    if (file == 0) {
        set_error("dlopen: null path");

        return 0;
    }

    if (ld_mode_valid(mode) != 0) {
        set_error("dlopen: invalid mode");

        return 0;
    }

    const int handle = handle_reserve();
    if (handle < 0) {
        set_error("dlopen: handle limit reached");

        return 0;
    }

    int group[LD_MAX_MODULES];
    int added[LD_MAX_MODULES];
    int group_count = 0;
    int added_count = 0;
    int root        = -1;
    int is_new      = 0;

    if (load_module(file, mode, &root, &is_new) != 0)
        goto fail;

    /* An initializer that loads its own image would get a handle to an object
       whose constructors are still running, and the outer frame would publish
       or retire the same module afterwards.  Refuse that one recursion. */
    if (g_init_depth != 0 && module_pinned(root)) {
        set_error_path("dlopen: module is initializing: ", g_modules[root].name);
        goto fail;
    }

    if (is_new)
        added[added_count++] = root;

    if (load_closure(root, mode, group, &group_count, added, &added_count) != 0) {
        discard_added(added, added_count);
        goto fail;
    }

    begin_relocation_scope(group, group_count);

    const int relocation = relocate_added(added, added_count);

    end_relocation_scope();

    if (relocation != 0) {
        discard_added(added, added_count);
        set_error("dlopen: relocation failed");
        goto fail;
    }

    resolve_ifuncs();

    /* Import slots and IFUNC results are final, and TLS is not in play for
       dlopen images: harden the new group's RELRO pages before constructors. */
    apply_relro_added(added, added_count);

    initialize_group(group, group_count, added, added_count);

    for (int i = 0; i < group_count; ++i) {
        ld_module* module = &g_modules[group[i]];

        ++module->refcount;

        module->pending = 0;

        if ((mode & RTLD_GLOBAL) != 0)
            module->in_global = 1;

        if ((mode & RTLD_NODELETE) != 0)
            module->nodelete = 1;
    }

    struct ld_handle* entry = &g_handles[handle];

    entry->used     = 1;
    entry->root     = root;
    entry->refcount = 1;
    entry->nodelete = (mode & RTLD_NODELETE) != 0;
    entry->ndeps    = group_count;

    for (int i = 0; i < group_count; ++i) {
        entry->deps[i] = group[i];
    }

    return handle_value(handle);

fail:
    handle_release(handle);

    return 0;
}

void* dlopen(const char* file, int mode) {
    if (loader_enter("dlopen: loader recursion too deep") != 0)
        return 0;

    void* handle = dlopen_impl(file, mode);

    loader_leave();

    return handle;
}

static int retry_pending_group(struct ld_handle* entry, uintptr_t return_address,
                               int* unmap_failed) {
    int remaining = 0;

    *unmap_failed = 0;
    entry->used   = 0;

    for (int i = entry->ndeps - 1; i >= 0; --i) {
        const int index = entry->deps[i];

        ld_module* module = &g_modules[index];

        if (!module->used || !module->pending)
            continue;

        if (module_pinned(index) || module->refcount != 0 || !module->dynamic ||
            module->nodelete || module_in_live_handle(index) ||
            module_referenced(index) || !unload_safe(module, return_address)) {
            module->in_global = 0;
            module->pending   = 1;
            remaining         = 1;

            continue;
        }

        if (astia_dlunmap(module->base) < 0) {
            module->in_global = 0;
            module->pending   = 1;
            remaining         = 1;
            *unmap_failed     = 1;

            set_error_path("dlclose: cannot unmap ", module->name);

            continue;
        }

        module_retire(module);
    }

    return remaining;
}

static int dlclose_impl(void* handle, uintptr_t return_address) {
    struct ld_handle* entry = handle_from(handle);
    if (entry == 0) {
        set_error("dlclose: invalid handle");

        return -1;
    }

    const int handle_index = (int) (entry - g_handles);

    if (entry->ndeps < 0 || entry->ndeps > LD_MAX_MODULES) {
        set_error("dlclose: invalid handle");

        return -1;
    }

    if (entry->closing) {
        set_error("dlclose: handle is closing");

        return -1;
    }

    if (entry->refcount > 1) {
        --entry->refcount;

        return 0;
    }

    if (entry->pending) {
        int unmap_failed = 0;

        const int remaining = retry_pending_group(entry, return_address, &unmap_failed);

        if (remaining)
            entry->used = 1;
        else
            handle_release(handle_index);

        if (unmap_failed)
            return -1;

        return 0;
    }

    int       group[LD_MAX_MODULES]     = {0};
    int       zero[LD_MAX_MODULES]      = {0};
    int       candidate[LD_MAX_MODULES] = {0};
    const int count                     = entry->ndeps;

    for (int i = 0; i < count; ++i) {
        group[i]     = entry->deps[i];
        zero[i]      = 0;
        candidate[i] = 0;
    }

    /* Keep the slot reserved for this frame: a nested dlopen must not reuse
       it, and a nested dlclose of the same handle is refused above. */
    entry->closing = 1;

    int deferred     = 0;
    int unmap_failed = 0;

    for (int i = 0; i < count; ++i) {
        ld_module* module = &g_modules[group[i]];

        if (module->refcount > 0)
            --module->refcount;

        zero[i] = module->refcount == 0;
    }

    for (int i = 0; i < count; ++i) {
        ld_module* module = &g_modules[group[i]];

        if (!zero[i] || !module->used || !module->dynamic)
            continue;

        if (module->nodelete) {
            module->in_global = 0;
            module->pending   = 0;

            continue;
        }

        if (module_in_live_handle(group[i]))
            continue;

        if (module_pinned(group[i]) || !unload_safe(module, return_address)) {
            module->in_global = 0;
            module->pending   = 1;
            deferred          = 1;

            continue;
        }

        candidate[i] = 1;
    }

    /* A candidate can still be needed by a used module that is not itself
       unloadable (NODELETE, another handle, or a startup image).  Remove
       those until the candidate set is closed. */
    int changed = 1;

    while (changed) {
        changed = 0;

        for (int i = 0; i < count; ++i) {
            if (candidate[i] &&
                module_referenced_by_non_candidate(group[i], group, count, candidate)) {
                candidate[i] = 0;
                changed      = 1;
            }
        }
    }

    /* The group is post-order (dependencies first), so reverse iteration
       finalizes dependents before their dependencies.  Finalizers run only
       for the candidate set; they are user code, so their images stay pinned
       until every one of them has returned.  The unload decision is
       revalidated afterwards. */
    const uint32_t pinned = pin_enter(group, candidate, count);

    for (int i = count - 1; i >= 0; --i) {
        if (candidate[i] && !g_modules[group[i]].finalized)
            run_module_finalizer(&g_modules[group[i]]);
    }

    pin_leave(pinned);

    for (int i = count - 1; i >= 0; --i) {
        if (!candidate[i])
            continue;

        const int index = group[i];

        ld_module* module = &g_modules[index];

        if (module->refcount != 0 || !module->used || !module->dynamic ||
            module->nodelete || module_in_live_handle(index) ||
            module_referenced(index) || !unload_safe(module, return_address)) {
            module->in_global = 0;
            module->pending   = 1;
            deferred          = 1;

            continue;
        }

        if (astia_dlunmap(module->base) < 0) {
            module->in_global = 0;
            module->pending   = 1;
            unmap_failed      = 1;

            set_error_path("dlclose: cannot unmap ", module->name);

            continue;
        }

        module_retire(module);
    }

    entry->closing = 0;

    if (deferred || unmap_failed)
        entry->pending = 1;
    else
        handle_release(handle_index);

    if (unmap_failed)
        return -1;

    return 0;
}

int dlclose(void* handle) {
    /* __builtin_return_address(0) here is the caller of dlclose, not the
       implementation frame; it decides whether that caller still executes
       inside a module. */
    const uintptr_t return_address = (uintptr_t) __builtin_return_address(0);

    if (loader_enter("dlclose: loader recursion too deep") != 0)
        return -1;

    const int result = dlclose_impl(handle, return_address);

    loader_leave();

    return result;
}

static void* dlsym_impl(void* handle, const char* name) {
    if (name == 0) {
        set_error("dlsym: null name");

        return 0;
    }

    uint64_t value = 0;

    int found   = 0;
    int invalid = 0;

    const struct ld_handle* entry = 0;

    if (handle == RTLD_DEFAULT) {
        for (int module = 0; module < g_module_count; ++module) {
            const ld_module* image = &g_modules[module];

            if (!image->used || image->prelinked || !image->in_global)
                continue;

            if (lookup_symbol_value(image, name, &value)) {
                found = 1;

                break;
            }
        }
    }
    else {
        entry = handle_from(handle);
        if (entry == 0) {
            set_error("dlsym: invalid handle");

            invalid = 1;
        }
        else if (entry->root >= 0 && entry->root < g_module_count &&
                 g_modules[entry->root].used &&
                 lookup_symbol_value(&g_modules[entry->root], name, &value)) {
            found = 1;
        }
        else {
            for (int i = 0; i < entry->ndeps; ++i) {
                if (entry->deps[i] == entry->root)
                    continue;

                const ld_module* image = &g_modules[entry->deps[i]];

                if (!image->used)
                    continue;

                if (lookup_symbol_value(image, name, &value)) {
                    found = 1;

                    break;
                }
            }
        }
    }

    if (found)
        return (void*) (uintptr_t) value;

    if (!invalid)
        set_error_path("dlsym: symbol not found: ", name);

    return 0;
}

void* dlsym(void* handle, const char* name) {
    if (loader_enter("dlsym: loader recursion too deep") != 0)
        return 0;

    void* symbol = dlsym_impl(handle, name);

    loader_leave();

    return symbol;
}

char* dlerror(void) {
    return ld_error_take(ld_thread_pointer());
}

int dl_iterate_phdr(int (*callback)(struct dl_phdr_info*, size_t, void*), void* data) {
    if (callback == 0)
        return 0;

    /* One snapshot for the whole walk, so every image reports the same
       generation even if the callback itself touches the loader. */
    const uint64_t adds = g_load_adds;
    const uint64_t subs = g_load_subs;

    for (int module = 0; module < g_module_count; ++module) {
        const ld_module* image = &g_modules[module];

        if (!image->used)
            continue;

        struct dl_phdr_info info = {
            .dlpi_addr      = image->base,
            .dlpi_name      = image->name,
            .dlpi_phdr      = image->phdr,
            .dlpi_phnum     = (uint16_t) image->phnum,
            .dlpi_adds      = adds,
            .dlpi_subs      = subs,
            .dlpi_tls_modid = image->tls_memsz != 0 ? image->id : 0,
            .dlpi_tls_data  = 0,
        };

        const int result = callback(&info, sizeof info, data);

        if (result != 0)
            return result;
    }

    return 0;
}

/* The dynamic loader cannot be a DT_NEEDED library: it is the ELF
 * interpreter.  Programs link libc, so libc exports the dlfcn entry points
 * as trampolines that resolve these names from the interpreter instead of
 * carrying a second, crippled implementation. */
__attribute__((visibility("default"))) void* __astia_dlopen(const char* file, int mode) {
    return dlopen(file, mode);
}

__attribute__((visibility("default"))) int __astia_dlclose(void* handle) {
    return dlclose(handle);
}

__attribute__((visibility("default"))) void* __astia_dlsym(void*       handle,
                                                           const char* name) {
    return dlsym(handle, name);
}

__attribute__((visibility("default"))) char* __astia_dlerror(void) {
    return dlerror();
}

__attribute__((visibility("default"))) int
__astia_dl_iterate_phdr(int (*callback)(struct dl_phdr_info*, size_t, void*),
                        void* data) {
    return dl_iterate_phdr(callback, data);
}

/* ------------------------------------------------------------------ */
/* Startup                                                             */
/* ------------------------------------------------------------------ */

/* The initial stack is an array of native words: uintptr_t, not uint64_t.
 * On an LP64 machine the two are identical, but on ILP32 (armv7, i686,
 * mips, sparc) a uint64_t walk is 4 bytes off per slot and reads past the
 * stack top. */
static uintptr_t* auxv_value(uintptr_t* sp, int64_t tag) {
    uintptr_t* cursor = sp + 1 + sp[0] + 1; /* argc, argv[], NULL */

    while (*cursor != 0) {
        ++cursor;
    } /* envp */

    ++cursor; /* NULL */

    while (cursor[0] != AT_NULL) {
        if ((int64_t) cursor[0] == tag)
            return &cursor[1];

        cursor += 2;
    }

    return 0;
}

/* The load bias of the main image.  PT_PHDR gives it directly.  A payload
   built without that segment is spec-legal, so fall back to the bias the
   kernel recorded in auxv; without either, refuse to guess: a wrong bias
   turns every symbol into garbage instead of failing. */
static int payload_base(const ld_phdr* phdr, uint32_t phnum, uint64_t at_phdr,
                        const uintptr_t* at_base, uint64_t* out) {
    for (uint32_t i = 0; i < phnum; ++i) {
        if (phdr[i].p_type == PT_PHDR) {
            *out = at_phdr - phdr[i].p_vaddr;

            return 0;
        }
    }

    if (at_base != 0) {
        *out = *at_base;

        return 0;
    }

    return -1;
}

static int interpreter_module(uint64_t base) {
    const ld_ehdr* header = (const ld_ehdr*) (uintptr_t) base;

    if (header->e_ident[0] != 0x7f || header->e_ident[1] != 'E' ||
        header->e_ident[2] != 'L' || header->e_ident[3] != 'F' ||
        header->e_phentsize != sizeof(ld_phdr) || header->e_phnum == 0)
        return -1;

    if (g_module_count == LD_MAX_MODULES)
        return -1;

    ld_module* module = &g_modules[g_module_count];

    const ld_phdr* phdr = (const ld_phdr*) (uintptr_t) (base + header->e_phoff);

    if (module_init(module, base, phdr, header->e_phnum) != 0)
        return -1;

    module_activate(module);

    module->startup   = 1;
    module->prelinked = 1;
    module->refcount  = 1;
    module->in_global = 1;

    (void) copy_bounded(module->name, "/lib/ld.astia.so");

    ++g_module_count;

    return 0;
}

/* The interpreter runs before any library is loaded, so its own RELATIVE
   relocations must be applied here.  The kernel does apply RELATIVE entries
   (DT_RELA and DT_REL alike) to the images it maps at exec time, but a
   second pass is harmless: apply_relative_range skips slots that already
   hold their biased value, and the interpreter's base is far above its
   image end, so that test is exact.
   The slots live in PT_GNU_RELRO, which a previous pass may have protected
   already, so the writes go through relocate_relative_slot's RELRO path. */
static void self_relocate(uint64_t base) {
    const ld_ehdr* header = (const ld_ehdr*) (uintptr_t) base;

    if (header->e_ident[0] != 0x7f || header->e_ident[1] != 'E' ||
        header->e_ident[2] != 'L' || header->e_ident[3] != 'F' ||
        header->e_phentsize != sizeof(ld_phdr) || header->e_phnum == 0)
        return;

    const ld_phdr* phdr = (const ld_phdr*) (uintptr_t) (base + header->e_phoff);

    uint64_t      vaddr_end    = 0;
    uint64_t      relro_start  = 0;
    uint64_t      relro_end    = 0;
    const ld_dyn* dynamic      = 0;
    uint64_t      dynamic_size = 0;

    for (uint32_t i = 0; i < header->e_phnum; ++i) {
        if (phdr[i].p_type == PT_LOAD &&
            phdr[i].p_vaddr <= UINT64_MAX - phdr[i].p_memsz &&
            phdr[i].p_vaddr + phdr[i].p_memsz > vaddr_end)
            vaddr_end = phdr[i].p_vaddr + phdr[i].p_memsz;

        if (phdr[i].p_type == PT_GNU_RELRO && phdr[i].p_memsz != 0 &&
            phdr[i].p_vaddr <= UINT64_MAX - phdr[i].p_memsz &&
            base <= UINT64_MAX - phdr[i].p_vaddr) {
            relro_start = base + phdr[i].p_vaddr;
            relro_end   = relro_start + phdr[i].p_memsz;
        }

        if (phdr[i].p_type == PT_DYNAMIC) {
            dynamic      = (const ld_dyn*) (uintptr_t) (base + phdr[i].p_vaddr);
            dynamic_size = phdr[i].p_filesz;
        }
    }

    if (dynamic == 0 || dynamic_size < sizeof(ld_dyn))
        return;

    /* The linker rounds RELRO up to a page boundary, so the header can
       reach past the end of the LOAD that maps it.  Clamp to the mapped
       bytes like module_init does; a target beyond them is not writable. */
    if (relro_end > relro_start) {
        const ld_phdr* relro_segment =
            image_segment(phdr, header->e_phnum, relro_start - base);

        if (relro_segment == 0 ||
            relro_segment->p_vaddr > UINT64_MAX - relro_segment->p_memsz) {
            relro_start = relro_end = 0;
        }
        else {
            const uint64_t segment_vend = relro_segment->p_vaddr + relro_segment->p_memsz;

            if (base > UINT64_MAX - segment_vend || relro_end > base + segment_vend)
                relro_end = base + segment_vend;

            if (relro_end <= relro_start)
                relro_start = relro_end = 0;
        }
    }

    uint64_t rel = 0, relsz = 0, rela = 0, relasz = 0;

    for (uint64_t i = 0; i < dynamic_size / sizeof(ld_dyn); ++i) {
        const ld_dyn* entry = &dynamic[i];

        if (entry->d_tag == DT_NULL)
            break;

        if (entry->d_tag == DT_REL)
            rel = entry->d_val;
        else if (entry->d_tag == DT_RELSZ)
            relsz = entry->d_val;
        else if (entry->d_tag == DT_RELA)
            rela = entry->d_val;
        else if (entry->d_tag == DT_RELASZ)
            relasz = entry->d_val;
    }

    if (rel != 0 && relsz != 0)
        apply_relative_range(base, vaddr_end, phdr, header->e_phnum, relro_start,
                             relro_end, (const ld_reloc*) (uintptr_t) (base + rel),
                             relsz);

    if (rela != 0 && relasz != 0)
        apply_relative_range(base, vaddr_end, phdr, header->e_phnum, relro_start,
                             relro_end, (const ld_reloc*) (uintptr_t) (base + rela),
                             relasz);
}

__attribute__((visibility("hidden"))) uint64_t ld_main(uintptr_t* sp) {
    const uintptr_t* at_phdr  = auxv_value(sp, AT_PHDR);
    const uintptr_t* at_phnum = auxv_value(sp, AT_PHNUM);
    const uintptr_t* at_phent = auxv_value(sp, AT_PHENT);
    const uintptr_t* at_entry = auxv_value(sp, AT_ENTRY);
    const uintptr_t* at_base  = auxv_value(sp, AT_BASE);

    if (at_base != 0 && *at_base != 0)
        self_relocate(*at_base);

    if (at_phdr == 0 || at_phnum == 0 || at_phent == 0 || at_entry == 0 ||
        *at_phent != sizeof(ld_phdr) || *at_phnum == 0)
        astia_exit(110);

    const ld_phdr* phdr  = (const ld_phdr*) *at_phdr;
    const uint32_t phnum = (uint32_t) *at_phnum;

    const uintptr_t* at_tls_base  = auxv_value(sp, AT_ASTIA_TLS_BASE);
    const uintptr_t* at_tls_tp    = auxv_value(sp, AT_ASTIA_TLS_TP);
    const uintptr_t* at_tls_limit = auxv_value(sp, AT_ASTIA_TLS_LIMIT);
    const uint64_t   tls_base     = at_tls_base != 0 ? (uint64_t) *at_tls_base : 0;
    const uint64_t   tls_tp       = at_tls_tp != 0 ? (uint64_t) *at_tls_tp : 0;
    const uint64_t   tls_limit    = at_tls_limit != 0 ? (uint64_t) *at_tls_limit : 0;

    const uintptr_t* at_payload_base = auxv_value(sp, AT_ASTIA_PAYLOAD_BASE);
    uint64_t         base            = 0;

    if (payload_base(phdr, phnum, *at_phdr, at_payload_base, &base) != 0)
        astia_exit(115);

    if (module_init(&g_modules[g_module_count++], base, phdr, phnum) != 0)
        astia_exit(111);

    module_activate(&g_modules[0]);

    g_modules[0].startup   = 1;
    g_modules[0].refcount  = 1;
    g_modules[0].in_global = 1;

    /* Skip the RELATIVE pass only when the kernel says it already applied
       it.  An older kernel that does not publish the flag keeps the
       relative_slot_applied() heuristic in charge. */
    const uintptr_t* at_relocated = auxv_value(sp, AT_ASTIA_EXEC_RELOCATED);

    if (at_relocated != 0 && *at_relocated != 0)
        g_modules[0].kernel_relocated = 1;

    /* Breadth-first over DT_NEEDED.  dlmap is identity-keyed, so a second
       request for an already-mapped image returns the same base; comparing
       bases deduplicates diamond dependencies without a name list. */
    for (int module = 0; module < g_module_count; ++module) {
        for (uint64_t dynamic_index = 0;; ++dynamic_index) {
            const ld_dyn* entry = dynamic_entry(&g_modules[module], dynamic_index);
            if (entry == 0)
                break;

            if (entry->d_tag != DT_NEEDED)
                continue;

            char path[LD_PATH_MAX];

            if (build_path(path, g_modules[module].strtab + entry->d_val) != 0)
                astia_exit(112);

            const long fd = ld_open(path);
            if (fd < 0) {
                ld_report("open", path, 0, fd);
                astia_exit(113);
            }

            astia_dl_info info = {0};

            const long mapped = astia_dlmap((int32_t) fd, 0, &info);

            ld_close(fd);

            /* On ILP32 the load bias is a high user address (0x8..-0xbff...)
               and reads back as a negative long, so only the small negative
               errno range is a failure; success fills info.base. */
            if (info.base == 0 && mapped < 0 && mapped > -4096)
                astia_exit(114);

            int seen = 0;

            for (int i = 0; i < g_module_count; ++i) {
                if (g_modules[i].base == info.base)
                    seen = 1;
            }

            if (seen)
                continue;

            if (g_module_count == LD_MAX_MODULES)
                astia_exit(116);

            ld_module* loaded = &g_modules[g_module_count];

            if (module_init(loaded, info.base, (const ld_phdr*) (uintptr_t) info.phdr,
                            info.phnum) != 0) {
                ld_report("init", path, 0, -1);
                astia_exit(127);
            }

            module_activate(loaded);

            loaded->startup   = 1;
            loaded->refcount  = 1;
            loaded->in_global = 1;
            loaded->span      = info.span;
            loaded->phdr      = (const ld_phdr*) (uintptr_t) info.phdr;
            loaded->phnum     = info.phnum;

            set_module_name(loaded, path);

            ++g_module_count;
        }
    }

    if (at_base == 0 || *at_base == 0 || interpreter_module(*at_base) != 0)
        astia_exit(117);

    for (int module = 0; module < g_module_count; ++module) {
        g_modules[module].id = (uint32_t) (module + 1);
    }

    if (layout_tls(g_modules, g_module_count, tls_base, tls_tp, tls_limit) != 0)
        astia_exit(119);

    /* Now that every image is mapped, resolve each one's relocations. */
    for (int module = 0; module < g_module_count; ++module) {
        if (g_modules[module].prelinked)
            continue;

        const int rela = apply_rela(&g_modules[module], g_modules[module].rela,
                                    g_modules[module].rela_size, 0, 0);
        if (rela != 0)
            astia_exit(120 + rela);

        uint64_t pending = 0;

        int lazy = g_modules[module].lazy;

#if defined(__aarch64__) || defined(__arm__) || defined(__mips__) || \
    defined(__i386__) || defined(__powerpc__)
        /* No ppc64/AArch64/ARMv7/MIPS/i386 lazy PLT stub yet: resolve every
           JUMP_SLOT eagerly.  The ppc64 .glink stub branches to GOT[2] (our
           spin shim), the AArch64 PLT passes its symbol slot on the stack,
           which this resolver does not decode, the ARMv7 lazy entry is a
           trap, and the i686 entry is a deliberate ud2, so eager binding
           keeps calls working. */
        lazy = 0;
#endif

        const int plt = apply_rela(&g_modules[module], g_modules[module].jmprel,
                                   g_modules[module].pltrel_size, lazy, &pending);
        if (plt != 0)
            astia_exit(130 + plt);

        if (lazy)
            setup_lazy_binding(&g_modules[module], module, pending);
    }

#if LD_REL_IN_FIELD
    /* MIPS global GOT: entries [LOCAL_GOTNO, ...) correspond to dynamic
     * symbols [GOTSYM, ...) and carry no .rel.dyn entry, so the linker must
     * resolve and fill them itself (e.g. environ imported by crt0). */
    for (int module = 0; module < g_module_count; ++module) {
        ld_module* image = &g_modules[module];

        if (image->pltgot == 0)
            continue;

        const uint64_t local   = dyn_tag(image, DT_MIPS_LOCAL_GOTNO);
        const uint64_t got_sym = dyn_tag(image, DT_MIPS_GOTSYM);

        /* No MIPS GOT tags: not a MIPS-ABI image, leave its GOT alone. */
        if (local == 0)
            continue;

        /* Local GOT entries are addresses into the image and need the load
         * bias; the linker may not emit a REL32 entry for them.  Zero stays
         * zero and flag words (0x80000000) stay untouched. */
        for (uint64_t index = 0; index < local; ++index) {
            const uint64_t value = image->pltgot[index];

            if (value < 0x80000000u && value < image->base)
                image->pltgot[index] = value + image->base;
        }

        for (uint64_t index = local; got_sym + (index - local) < image->symbol_count;
             ++index) {
            const uint32_t   symbol_index = (uint32_t) (got_sym + (index - local));
            const ld_sym*    symbol       = &image->symtab[symbol_index];
            const ld_sym*    definition   = 0;
            const ld_module* owner        = 0;

            if (find_symbol(g_modules, g_module_count, image, symbol_index,
                            image->strtab + symbol->st_name, &definition, &owner) != 0) {
                image->pltgot[index] = 0;

                continue;
            }

            image->pltgot[index] = owner->base + definition->st_value;
        }
    }
#endif

    copy_tls_templates(g_modules, g_module_count, tls_tp);

    resolve_ifuncs();

    /* Relocations, IFUNC slots and TLS writes are complete: harden the RELRO
       pages before any constructor of any module runs. */
    apply_relro(g_modules, g_module_count);

    const int argc = (int) sp[0];

    run_initializers(g_modules, g_module_count, argc, (char**) &sp[1],
                     (char**) &sp[1] + argc + 1);

    return *at_entry;
}

#if UINTPTR_MAX != UINT64_MAX
/*
 * The interpreter cannot depend on the libc it loads, so it carries its own
 * 8-byte atomics for the 32-bit ports (the ifunc queue and the DTV claim use
 * them).  A byte spinlock is enough: xchg is native on i386 and ldstub on
 * SPARC/V8.
 */
static unsigned char ld_atomic_lock;

static void ld_atomic_begin(void) {
    while (__atomic_exchange_n(&ld_atomic_lock, 1, __ATOMIC_ACQUIRE)) {
    }
}

static void ld_atomic_end(void) {
    __atomic_store_n(&ld_atomic_lock, 0, __ATOMIC_RELEASE);
}

unsigned long long __atomic_load_8(const volatile unsigned long long* pointer,
                                   int                                model) {
    (void) model;

    ld_atomic_begin();

    const unsigned long long value = *pointer;

    ld_atomic_end();

    return value;
}

void __atomic_store_8(volatile unsigned long long* pointer, unsigned long long value,
                      int model) {
    (void) model;

    ld_atomic_begin();

    *pointer = value;

    ld_atomic_end();
}

int __atomic_compare_exchange_8(volatile unsigned long long* pointer,
                                unsigned long long* expected, unsigned long long desired,
                                int weak, int success_model, int failure_model) {
    (void) weak;
    (void) success_model;
    (void) failure_model;

    ld_atomic_begin();

    const unsigned long long current = *pointer;

    int exchanged = 0;

    if (current == *expected) {
        *pointer  = desired;
        exchanged = 1;
    }
    else {
        *expected = current;
    }

    ld_atomic_end();

    return exchanged;
}

/* The generic size-taking forms; their C names are compiler builtins, so the
 * assembly labels carry the libatomic names. */
void ld_atomic_load(size_t size, void* memory, void* result,
                    int model) __asm__("__atomic_load");

void ld_atomic_load(size_t size, void* memory, void* result, int model) {
    (void) model;

    ld_atomic_begin();

    memcpy(result, memory, size);

    ld_atomic_end();
}

void ld_atomic_store(size_t size, void* memory, void* value,
                     int model) __asm__("__atomic_store");

void ld_atomic_store(size_t size, void* memory, void* value, int model) {
    (void) model;

    ld_atomic_begin();

    memcpy(memory, value, size);

    ld_atomic_end();
}

int ld_atomic_compare_exchange(size_t size, void* memory, void* expected, void* desired,
                               int success_model,
                               int failure_model) __asm__("__atomic_compare_exchange");

int ld_atomic_compare_exchange(size_t size, void* memory, void* expected, void* desired,
                               int success_model, int failure_model) {
    (void) success_model;
    (void) failure_model;

    ld_atomic_begin();

    int exchanged = 1;

    for (size_t index = 0; index < size; ++index) {
        if (((unsigned char*) memory)[index] != ((unsigned char*) expected)[index]) {
            exchanged = 0;

            break;
        }
    }

    if (exchanged)
        memcpy(memory, desired, size);
    else
        memcpy(expected, memory, size);

    ld_atomic_end();

    return exchanged;
}
#endif
