#include <string.h>
#include "librx.h"

void rx_init(rx_state_t *rx) { memset(rx, 0, sizeof *rx); }

void rx_feed(rx_state_t *rx, const frame_t *f)
{
    (void)rx; (void)f;
    /* TODO Phase 1: implement 0x1A2 multi-frame reassembly.
     * Must reproduce the latent assumption that all frames arrive
     * (v2 omits a middle frame -> fault). */
}
