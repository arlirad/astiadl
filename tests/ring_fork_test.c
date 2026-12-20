/* The loader ring is process-owned but its handle is static state that fork
   copies into the child.  The child must re-arm its own ring instead of
   submitting through the inherited slot, while the parent keeps its ring and
   its tag sequence.  This models the fork by running two copies of the state
   with different pids, exactly as the two address spaces would. */

#include "ring.h"

#include <stdio.h>

static int fails;

#define CHECK(condition)                                                \
    do {                                                                \
        if (!(condition)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++fails;                                                    \
        }                                                               \
    } while (0)

struct fake_ring {
    astia_rings header;
};

static struct fake_ring g_rings[2];
static int              g_setups;

long ld_test_ring_setup(astia_rings** out) {
    if (g_setups >= 2)
        return -1;

    *out = &g_rings[g_setups++].header;

    return 0;
}

int main(void) {
    struct ld_ring parent = {0};

    CHECK(ld_ring_acquire(&parent, 100) == &g_rings[0].header);
    CHECK(g_setups == 1);
    CHECK(ld_ring_next_tag(&parent) == 1);
    CHECK(ld_ring_next_tag(&parent) == 2);

    /* Same process: the cached ring is reused, no second setup. */
    CHECK(ld_ring_acquire(&parent, 100) == &g_rings[0].header);
    CHECK(g_setups == 1);

    /* fork: the child's copy still names the parent's ring and pid. */
    struct ld_ring child = parent;

    CHECK(ld_ring_acquire(&child, 101) == &g_rings[1].header);
    CHECK(g_setups == 2);
    CHECK(ld_ring_next_tag(&child) == 1);

    /* The parent is untouched: same ring, continuing tag sequence. */
    CHECK(ld_ring_acquire(&parent, 100) == &g_rings[0].header);
    CHECK(ld_ring_next_tag(&parent) == 3);

    /* A child whose setup fails gets NULL, never the inherited handle, on
       every later attempt. */
    struct ld_ring idle = parent;

    CHECK(ld_ring_acquire(&idle, 102) == NULL);
    CHECK(ld_ring_acquire(&idle, 102) == NULL);

    return fails != 0;
}
