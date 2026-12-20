#include "ring.h"

#include <stddef.h>

#ifdef LD_RING_TEST
long ld_test_ring_setup(astia_rings** out);
#define LD_RING_SETUP(out) ld_test_ring_setup(out)
#else
#define LD_RING_SETUP(out) astia_io_setup(64, 0, (out))
#endif

astia_rings* ld_ring_acquire(struct ld_ring* state, int pid) {
    if (state->ring != NULL && state->pid != pid) {
        /* Forked child: the inherited slot belongs to the parent.  Drop the
           handle and the shared tag sequence, then arm our own ring. */
        state->ring = NULL;
        state->tag  = 0;
    }

    if (state->ring == NULL) {
        astia_rings* ring = NULL;

        if (LD_RING_SETUP(&ring) < 0 || ring == NULL)
            return NULL;

        state->ring = ring;
        state->pid  = pid;
    }

    return state->ring;
}

uint64_t ld_ring_next_tag(struct ld_ring* state) {
    return ++state->tag;
}
