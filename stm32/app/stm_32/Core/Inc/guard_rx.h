/*
 * guard_rx.h - parser for the Pi's 0x7E0 GUARD_CMD frame (ACCEPT / ROLLBACK).
 * Portable C, no HAL: fed one byte at a time, host-tested against the QNX frame encoder.
 * Frame: A5 | 07 E0 | LEN=3 | SEQ | MF | cmd ver_major ver_minor | CRC16 | 5A
 */
#ifndef GUARD_RX_H
#define GUARD_RX_H
#include <stdint.h>
#include "../../../../../src/common/proto.h"

typedef struct {
    uint8_t  buf[FRAME_MAX_WIRE];
    uint8_t  n;
    uint32_t good, bad;          /* valid GUARD_CMD frames / frames rejected (CRC, length, ids) */
} guard_rx_t;

void guard_rx_init(guard_rx_t *g);
/* Returns 1 when a valid GUARD_CMD (cmd = GC_ACCEPT or GC_ROLLBACK) completed. */
int  guard_rx_byte(guard_rx_t *g, uint8_t b, uint8_t *cmd, uint8_t *vmaj, uint8_t *vmin);
#endif
