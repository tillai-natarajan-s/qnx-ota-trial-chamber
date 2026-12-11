/*
 * guard_rx_test.c - the STM32's 0x7E0 parser, fed with frames built by the QNX side's
 * own encoder (frame_encode, the one uart_gw uses), plus damaged and mixed streams.
 */
#include <stdio.h>
#include <string.h>
#include "frame.h"
#include "guard_rx.h"

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("  FAIL: %s\n", msg); fails++; } else printf("  ok:   %s\n", msg); } while (0)

static size_t mk(uint8_t *w, uint16_t id, uint8_t len, uint8_t seq, uint8_t d0, uint8_t d1, uint8_t d2)
{
    frame_t f; memset(&f, 0, sizeof f);
    f.id = id; f.len = len; f.seq = seq; f.mf = 0x01; f.data[0] = d0; f.data[1] = d1; f.data[2] = d2;
    return frame_encode(&f, w);
}
static int feed(guard_rx_t *g, const uint8_t *w, size_t n, uint8_t *cmd, uint8_t *a, uint8_t *b)
{
    int hits = 0;
    for (size_t i = 0; i < n; i++) if (guard_rx_byte(g, w[i], cmd, a, b)) hits++;
    return hits;
}

int main(void)
{
    guard_rx_t g; uint8_t w[64], cmd = 0, a = 0, b = 0; size_t n;

    printf("valid frames (built by the QNX encoder)\n");
    guard_rx_init(&g);
    n = mk(w, ID_GUARD_CMD, GC_LEN, 0, GC_ROLLBACK, 5, 0);
    CHECK(feed(&g, w, n, &cmd, &a, &b) == 1 && cmd == GC_ROLLBACK && a == 5 && b == 0, "ROLLBACK v5.0 decoded");
    n = mk(w, ID_GUARD_CMD, GC_LEN, 1, GC_ACCEPT, 3, 0);
    CHECK(feed(&g, w, n, &cmd, &a, &b) == 1 && cmd == GC_ACCEPT && a == 3 && b == 0, "ACCEPT v3.0 decoded");
    n = mk(w, ID_GUARD_CMD, GC_LEN, 2, GC_ROLLBACK, 2, 4);
    CHECK(feed(&g, w, n, &cmd, &a, &b) == 1 && a == 2 && b == 4, "ROLLBACK v2.4 (fault family minor) decoded");

    printf("noise, damage and mixed traffic\n");
    guard_rx_init(&g);
    { uint8_t noise[] = { 0x00, 0xA5, 0xA5, 0x12, 0xFF, 0xA5 };
      n = mk(w, ID_GUARD_CMD, GC_LEN, 3, GC_ROLLBACK, 4, 0);
      CHECK(feed(&g, noise, sizeof noise, &cmd, &a, &b) == 0 && feed(&g, w, n, &cmd, &a, &b) == 1 && a == 4,
            "garbage with stray SOF bytes before a frame, frame still found"); }
    guard_rx_init(&g);
    n = mk(w, ID_GUARD_CMD, GC_LEN, 4, GC_ACCEPT, 3, 0); w[6] ^= 0x40;          /* corrupt data byte */
    CHECK(feed(&g, w, n, &cmd, &a, &b) == 0 && g.bad >= 1, "bad CRC rejected");
    n = mk(w, ID_GUARD_CMD, GC_LEN, 5, GC_ACCEPT, 3, 0); w[n - 1] = 0x00;        /* bad EOF */
    CHECK(feed(&g, w, n, &cmd, &a, &b) == 0, "bad EOF rejected");
    n = mk(w, ID_GUARD_CMD, GC_LEN, 6, 9, 3, 0);                                  /* unknown cmd */
    CHECK(feed(&g, w, n, &cmd, &a, &b) == 0, "unknown command code rejected");
    n = mk(w, ID_GUARD_CMD, 2, 7, GC_ACCEPT, 3, 0);                               /* wrong LEN */
    CHECK(feed(&g, w, n, &cmd, &a, &b) == 0, "wrong LEN rejected");
    n = mk(w, ID_TBM_HEARTBEAT, 8, 8, GC_ROLLBACK, 3, 0);                         /* other id, same bytes */
    CHECK(feed(&g, w, n, &cmd, &a, &b) == 0, "a 0x100 frame is never a guard command");

    printf("recovery\n");
    guard_rx_init(&g);
    { uint8_t cut[64]; size_t m = mk(cut, ID_GUARD_CMD, GC_LEN, 9, GC_ROLLBACK, 3, 0);
      n = mk(w, ID_GUARD_CMD, GC_LEN, 10, GC_ACCEPT, 3, 0);
      memcpy(cut + m - 4, w, n);                                                   /* first frame truncated, next begins */
      CHECK(feed(&g, cut, m - 4 + n, &cmd, &a, &b) == 1 && cmd == GC_ACCEPT, "truncated frame, next valid frame still decoded"); }
    guard_rx_init(&g);
    { uint8_t two[64]; size_t m = mk(two, ID_GUARD_CMD, GC_LEN, 11, GC_ROLLBACK, 5, 0);
      n = mk(two + m, ID_GUARD_CMD, GC_LEN, 12, GC_ACCEPT, 3, 0);
      CHECK(feed(&g, two, m + n, &cmd, &a, &b) == 2, "two back-to-back frames both decoded"); }
    guard_rx_init(&g);
    { frame_t f; memset(&f, 0, sizeof f); f.id = ID_TBM_HEARTBEAT; f.len = 8; f.mf = 1;
      uint8_t hb[32], two[64]; size_t h = frame_encode(&f, hb);
      size_t m = mk(w, ID_GUARD_CMD, GC_LEN, 13, GC_ROLLBACK, 2, 1);
      memcpy(two, hb, h); memcpy(two + h, w, m); memcpy(two + h + m, hb, h);
      CHECK(feed(&g, two, h + m + h, &cmd, &a, &b) == 1 && cmd == GC_ROLLBACK, "guard frame found between telemetry frames"); }
    guard_rx_init(&g);
    n = mk(w, ID_GUARD_CMD, GC_LEN, 14, GC_ROLLBACK, 5, 0);
    { int hits = 0; for (size_t i = 0; i < n; i++) hits += guard_rx_byte(&g, w[i], &cmd, &a, &b);
      CHECK(hits == 1, "one byte at a time (as the UART interrupt delivers it)"); }

    if (fails) { printf("GUARD_RX TEST FAILED (%d)\n", fails); return 1; }
    printf("GUARD_RX TEST PASSED\n");
    return 0;
}
