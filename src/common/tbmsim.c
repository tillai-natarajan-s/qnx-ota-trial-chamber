#include <string.h>
#include "tbmsim.h"

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

void tbmsim_init(tbmsim_t *s, int version, uint64_t now_ms)
{
    memset(s, 0, sizeof *s);
    s->version = version;
    s->drop_every = 3;
    s->t0_ms = now_ms;
    s->next_hb = s->next_cs = s->next_us = now_ms;
    s->next_rc = now_ms + 500;
    s->target_rpm = 60;
}

static frame_t *mk(tbmsim_t *s, frame_t *f, uint16_t id, uint8_t len, uint8_t mf)
{
    memset(f, 0, sizeof *f);
    f->id = id; f->len = len; f->mf = mf;
    f->seq = s->seq[id & 0x7FF]++;
    return f;
}

int tbmsim_poll(tbmsim_t *s, uint64_t now, frame_t *out, int max)
{
    int n = 0;
    uint8_t vmaj = (uint8_t)s->version, vmin = 0;

    if (now >= s->next_hb && n < max) {
        frame_t *f = mk(s, &out[n++], ID_TBM_HEARTBEAT, HB_LEN, 0x01);
        f->data[0] = vmaj; f->data[1] = vmin;
        put32(&f->data[2], (uint32_t)(now - s->t0_ms));
        f->data[6] = 0x03;
        f->data[7] = (s->version == 1) ? 0 : 1;
        s->next_hb += 100;
    }
    if (now >= s->next_cs && n < max) {
        frame_t *f = mk(s, &out[n++], ID_CONN_STATUS, CS_LEN, 0x01);
        /* v5 fault: legal values, but 10x message rate and a jumpy speed field */
        put16(&f->data[0], s->version == 5 ? (uint16_t)(200 + (s->rc_count * 7919u + (uint32_t)(now / 20)) % 400u) : 425);
        f->data[2] = 87; f->data[3] = 1; f->data[4] = 36;
        s->next_cs += (s->version == 5) ? 20 : 200;
    }
    if (now >= s->next_us && n < max) {
        frame_t *f = mk(s, &out[n++], ID_UPDATE_STATUS, US_LEN, 0x01);
        f->data[0] = (s->version == 1) ? UPD_COMMITTED : UPD_PENDING;
        f->data[1] = vmaj; f->data[2] = vmin;
        f->data[3] = (s->version == 1) ? 0 : 1;
        s->next_us += 1000;
    }
    if (now >= s->next_rc && n + RC_FRAMES <= max) {
        s->req_id++; s->rc_count++;
        int drop2 = (s->version == 2) && (s->rc_count % (uint32_t)s->drop_every == 0);
        for (uint8_t i = 0; i < RC_FRAMES; i++) {
            if (i == 2 && drop2) continue;                 /* v2 fault: frame 2 missing */
            frame_t *f = mk(s, &out[n++], ID_REMOTE_CMD, RC_LEN, (uint8_t)((i << 4) | RC_FRAMES));
            switch (i) {
            case 0: put32(&f->data[0], s->req_id); f->data[4] = 1; f->data[5] = 0; put16(&f->data[6], 80); break;
            case 1:   /* v4 fault: structurally perfect, dangerous values (full speed, huge acceleration) */
                put16(&f->data[0], s->version == 4 ? 120 : s->target_rpm);
                put16(&f->data[2], s->version == 4 ? 500 : 30);
                f->data[4] = 0; break;
            case 2: f->data[0] = 2; f->data[1] = 70; break;
            case 3: put32(&f->data[0], (uint32_t)(now - s->t0_ms)); break;
            }
        }
        s->next_rc += 2000;
    }
    return n;
}
