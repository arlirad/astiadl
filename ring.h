#pragma once

#include <astia/api/aio.h>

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
 */
struct ld_ring {
    astia_rings* ring;
    uint64_t     tag;
    int          pid;
};

/* The ring usable by `pid`, setting one up when none is cached or the cached
 * one was inherited from another process.  NULL when setup fails; the stale
 * handle is never returned in that case. */
astia_rings* ld_ring_acquire(struct ld_ring* state, int pid);

/* Next submission tag, unique within the acquired ring. */
uint64_t ld_ring_next_tag(struct ld_ring* state);
