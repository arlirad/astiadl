#pragma once

#include <astia/api/aio.h>

#include <stddef.h>
#include <stdint.h>

/* The loader's one AIO ring for file access.
 *
 * The ring slot is process-owned, but this handle is plain static state that
 * fork copies into the child.  `pid` records which process acquired the ring;
 * it is the epoch that makes an inherited handle detectable.  A child drops
 * the inherited handle on first use and sets up its own ring lazily, while the
 * parent keeps its ring and its tag sequence.
 *
 * The inherited mapping keeps the parent's ring alive until the child exits -
 * the child never unmaps what it does not own - but the pid check prevents any
 * submission through it from the child.
 *
 * Everything lives in this header so a consumer that includes ld.c (the
 * kernel host tests) stays self-sufficient; the standalone astia_dl_ring_fork
 * test supplies the setup seam below.
 */
struct ld_ring {
    astia_rings* ring;
    uint64_t     tag;
    int          pid;
};

#ifdef LD_RING_TEST
long ld_test_ring_setup(astia_rings** out);

static inline long ld_ring_setup(astia_rings** out) {
    return ld_test_ring_setup(out);
}
#else
static inline long ld_ring_setup(astia_rings** out) {
    return astia_io_setup(64, 0, out);
}
#endif

/* The ring usable by `pid`, setting one up when none is cached or the cached
 * one was inherited from another process.  NULL when setup fails; the stale
 * handle is never returned in that case. */
static inline astia_rings* ld_ring_acquire(struct ld_ring* state, int pid) {
    if (state->ring != NULL && state->pid != pid) {
        /* Forked child: the inherited slot belongs to the parent.  Drop the
           handle and the shared tag sequence, then arm our own ring. */
        state->ring = NULL;
        state->tag  = 0;
    }

    if (state->ring == NULL) {
        astia_rings* ring = NULL;

        if (ld_ring_setup(&ring) < 0 || ring == NULL)
            return NULL;

        state->ring = ring;
        state->pid  = pid;
    }

    return state->ring;
}

/* Next submission tag, unique within the acquired ring. */
static inline uint64_t ld_ring_next_tag(struct ld_ring* state) {
    return ++state->tag;
}
