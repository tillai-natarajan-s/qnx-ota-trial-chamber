/* frame.h - wire encoder / streaming decoder for the STM32 <-> Pi link */
#ifndef FRAME_H
#define FRAME_H
#include <stddef.h>
#include "proto.h"

uint16_t crc16_ccitt(const uint8_t *p, size_t n);

/* Encode f into buf (>= FRAME_MAX_WIRE bytes). Returns bytes written. */
size_t frame_encode(const frame_t *f, uint8_t *buf);

typedef struct {
    uint8_t  buf[FRAME_MAX_WIRE];
    size_t   n;
    /* statistics */
    uint32_t ok, crc_err, framing_err, resync_bytes;
} frame_dec_t;

void frame_dec_init(frame_dec_t *d);
/* Feed one byte. Returns 1 and fills *out when a valid frame completes. */
int  frame_dec_byte(frame_dec_t *d, uint8_t b, frame_t *out);

#endif
