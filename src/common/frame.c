#include <string.h>
#include "frame.h"

uint16_t crc16_ccitt(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xFFFF;
    while (n--) {
        crc ^= (uint16_t)(*p++) << 8;
        for (int i = 0; i < 8; i++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

size_t frame_encode(const frame_t *f, uint8_t *b)
{
    size_t i = 0;
    uint8_t len = f->len > FRAME_MAX_DATA ? FRAME_MAX_DATA : f->len;
    b[i++] = FRAME_SOF;
    b[i++] = (uint8_t)(f->id >> 8);
    b[i++] = (uint8_t)(f->id & 0xFF);
    b[i++] = len;
    b[i++] = f->seq;
    b[i++] = f->mf;
    memcpy(&b[i], f->data, len); i += len;
    uint16_t crc = crc16_ccitt(&b[1], 5u + len);
    b[i++] = (uint8_t)(crc >> 8);
    b[i++] = (uint8_t)(crc & 0xFF);
    b[i++] = FRAME_EOF;
    return i;
}

void frame_dec_init(frame_dec_t *d) { memset(d, 0, sizeof *d); }

/* drop the first byte and rescan for the next SOF */
static void resync(frame_dec_t *d)
{
    size_t k;
    for (k = 1; k < d->n; k++)
        if (d->buf[k] == FRAME_SOF) break;
    d->resync_bytes += (uint32_t)k;
    memmove(d->buf, d->buf + k, d->n - k);
    d->n -= k;
}

int frame_dec_byte(frame_dec_t *d, uint8_t b, frame_t *out)
{
    if (d->n == 0 && b != FRAME_SOF) { d->resync_bytes++; return 0; }
    d->buf[d->n++] = b;

    for (;;) {
        if (d->n < 4) return 0;                       /* need LEN */
        uint8_t len = d->buf[3];
        if (len > FRAME_MAX_DATA) { d->framing_err++; resync(d); continue; }
        size_t need = FRAME_OVERHEAD + len;
        if (d->n < need) return 0;
        if (d->buf[need - 1] != FRAME_EOF) { d->framing_err++; resync(d); continue; }
        uint16_t crc = (uint16_t)((d->buf[6 + len] << 8) | d->buf[7 + len]);
        if (crc != crc16_ccitt(&d->buf[1], 5u + len)) { d->crc_err++; resync(d); continue; }

        out->id  = (uint16_t)((d->buf[1] << 8) | d->buf[2]);
        out->len = len;
        out->seq = d->buf[4];
        out->mf  = d->buf[5];
        memset(out->data, 0, sizeof out->data);
        memcpy(out->data, &d->buf[6], len);
        out->t_ns = 0;
        d->ok++;
        /* keep any bytes after this frame */
        memmove(d->buf, d->buf + need, d->n - need);
        d->n -= need;
        return 1;
    }
}
