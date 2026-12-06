/* librx - receiver library: parses telematics frames into receiver state.
 * Linked into drivectl (real path) and shadow (trial chamber). */
#ifndef LIBRX_H
#define LIBRX_H
#include "../common/proto.h"

typedef struct {
    uint8_t  drive_mode;
    uint16_t speed_limit_kph;
    uint8_t  eco;
    uint32_t last_req_id;
    /* multi-frame reassembly buffer */
    uint8_t  mf_buf[4 * FRAME_MAX_DATA];
    uint8_t  mf_have;
} rx_state_t;

void rx_init(rx_state_t *rx);
void rx_feed(rx_state_t *rx, const frame_t *f);

#endif
