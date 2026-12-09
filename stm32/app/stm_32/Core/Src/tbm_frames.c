/* V1 (known-good) traffic. Values match src/common/tbmsim.c. */
#include <string.h>
#include "tbm_frames.h"

#define VER_MAJOR 1
#define VER_MINOR 0
#define SLOT      0   /* slot A until the bootloader exists */

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }

static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xFFFF;
    while (n--) {
        crc ^= (uint16_t)(*p++ << 8);
        for (int i = 0; i < 8; i++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

static void send(tbm_t *t, uint16_t id, uint8_t *seq, uint8_t mf, const uint8_t *d, uint8_t len)
{
    uint8_t w[FRAME_MAX_WIRE];
    w[0] = FRAME_SOF;
    w[1] = (uint8_t)(id >> 8);
    w[2] = (uint8_t)id;
    w[3] = len;
    w[4] = (*seq)++;
    w[5] = mf;
    memcpy(&w[6], d, len);
    uint16_t crc = crc16(&w[1], 5u + len);
    w[6 + len] = (uint8_t)(crc >> 8);
    w[7 + len] = (uint8_t)crc;
    w[8 + len] = FRAME_EOF;
    t->tx(w, FRAME_OVERHEAD + len, t->ctx);
}

/* Wrap-safe "is it time?". After a long stall, restart the period (no burst). */
static int due(uint32_t now, uint32_t *next, uint32_t period)
{
    if ((int32_t)(now - *next) < 0) return 0;
    *next += period;
    if ((int32_t)(now - *next) >= 0) *next = now + period;
    return 1;
}

void tbm_init(tbm_t *t, uint32_t now, tbm_tx_fn tx, void *ctx)
{
    memset(t, 0, sizeof *t);
    t->t0 = t->next_hb = t->next_cs = t->next_us = now;
    t->next_rc = now + 500;
    t->upd_state = UPD_COMMITTED;
    t->tx = tx;
    t->ctx = ctx;
}

void tbm_poll(tbm_t *t, uint32_t now)
{
    uint8_t d[FRAME_MAX_DATA];

    if (due(now, &t->next_hb, 100)) {
        memset(d, 0, sizeof d);
        d[0] = VER_MAJOR; d[1] = VER_MINOR;
        put32(&d[2], now - t->t0);
        d[6] = 0x03; d[7] = SLOT;
        send(t, ID_TBM_HEARTBEAT, &t->seq_hb, 0x01, d, HB_LEN);
    }
    if (due(now, &t->next_cs, 200)) {
        memset(d, 0, sizeof d);
        put16(&d[0], 425);
        d[2] = 87; d[3] = 1; d[4] = 36;
        send(t, ID_CONN_STATUS, &t->seq_cs, 0x01, d, CS_LEN);
    }
    int periodic = due(now, &t->next_us, 1000);
    if (periodic || t->upd_state != t->upd_sent) {
        d[0] = t->upd_state; d[1] = VER_MAJOR; d[2] = VER_MINOR; d[3] = SLOT;
        send(t, ID_UPDATE_STATUS, &t->seq_us, 0x01, d, US_LEN);
        t->upd_sent = t->upd_state;
    }
    if (due(now, &t->next_rc, 2000)) {
        t->req_id++;
        for (uint8_t i = 0; i < RC_FRAMES; i++) {
            memset(d, 0, sizeof d);
            switch (i) {
            case 0: put32(&d[0], t->req_id); d[4] = 1; put16(&d[6], 80); break;
            case 1: put16(&d[0], 60); put16(&d[2], 30); break;
            case 2: d[0] = 2; d[1] = 70; break;
            default: put32(&d[0], now - t->t0); break;
            }
            send(t, ID_REMOTE_CMD, &t->seq_rc, (uint8_t)((i << 4) | RC_FRAMES), d, RC_LEN);
        }
    }
}
