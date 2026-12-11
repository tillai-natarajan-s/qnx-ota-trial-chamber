#include <string.h>
#include "guard_rx.h"

static uint16_t crc16(const uint8_t *p, uint32_t n)
{
    uint16_t crc = 0xFFFFu;
    while (n--) {
        crc ^= (uint16_t)((uint16_t)(*p++) << 8);
        for (int i = 0; i < 8; i++)
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
    }
    return crc;
}

void guard_rx_init(guard_rx_t *g) { memset(g, 0, sizeof *g); }

/* Drop the first byte of the buffer and resynchronise on the next SOF. */
static void resync(guard_rx_t *g)
{
    uint8_t i = 1;
    while (i < g->n && g->buf[i] != FRAME_SOF) i++;
    g->n = (uint8_t)(g->n - i);
    memmove(g->buf, g->buf + i, g->n);
}

int guard_rx_byte(guard_rx_t *g, uint8_t b, uint8_t *cmd, uint8_t *vmaj, uint8_t *vmin)
{
    if (g->n == 0 && b != FRAME_SOF) return 0;
    g->buf[g->n++] = b;

    for (;;) {
        if (g->n < 4) return 0;                                   /* LEN not in yet */
        uint8_t len = g->buf[3];
        if (len > FRAME_MAX_DATA) { g->bad++; resync(g); if (g->n == 0) return 0; continue; }
        uint8_t total = (uint8_t)(FRAME_OVERHEAD + len);
        if (g->n < total) return 0;                               /* frame incomplete */

        int ok = g->buf[total - 1] == FRAME_EOF &&
                 crc16(&g->buf[1], 5u + len) == (uint16_t)(((uint16_t)g->buf[6 + len] << 8) | g->buf[7 + len]);
        if (ok) {
            uint16_t id = (uint16_t)(((uint16_t)g->buf[1] << 8) | g->buf[2]);
            if (id == ID_GUARD_CMD && len == GC_LEN &&
                (g->buf[6] == GC_ACCEPT || g->buf[6] == GC_ROLLBACK)) {
                *cmd = g->buf[6]; *vmaj = g->buf[7]; *vmin = g->buf[8];
                g->good++;
                g->n = (uint8_t)(g->n - total);
                memmove(g->buf, g->buf + total, g->n);
                return 1;
            }
            g->bad += (id == ID_GUARD_CMD);                       /* ours but malformed; other ids are not an error */
            g->n = (uint8_t)(g->n - total);                       /* valid frame of another id: consume it whole */
            memmove(g->buf, g->buf + total, g->n);
            if (g->n == 0) return 0;
            continue;
        }
        g->bad++;
        resync(g);
        if (g->n == 0) return 0;
    }
}
