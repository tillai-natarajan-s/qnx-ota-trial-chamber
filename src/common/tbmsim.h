/* tbmsim.h - software stand-in for the STM32 telematics module.
 * Produces the same frames as firmware v1 / v2 so the QNX side can be
 * tested before (or without) the Nucleo board. */
#ifndef TBMSIM_H
#define TBMSIM_H
#include <stdint.h>
#include "proto.h"

typedef struct {
    int      version;          /* 1 = v1 good, 2 = v2 drops frame 2 of 0x1A2 (crashes librx), 3 = v3 good,
                                  4 = v4 dangerous values (120 rpm, accel 500; no crash),
                                  5 = v5 traffic drift (CONN_STATUS flood; all values legal) */
    int      drop_every;       /* v2: drop frame 2 in every Nth command (default 3) */
    uint64_t t0_ms, next_hb, next_cs, next_rc, next_us;
    uint8_t  seq[0x800];
    uint32_t req_id, rc_count;
    uint16_t target_rpm;
} tbmsim_t;

void tbmsim_init(tbmsim_t *s, int version, uint64_t now_ms);
/* Emit all frames due at now_ms into out[]. Returns count (<= max). */
int  tbmsim_poll(tbmsim_t *s, uint64_t now_ms, frame_t *out, int max);

#endif
