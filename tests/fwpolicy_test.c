/*
 * fwpolicy_test.c - host test of the firewall's routing/mode policy.
 * Drives fwpolicy with software-sender traffic through the wire codec.
 *
 * Scenarios:
 *   A  v1 steady, then v2 appears    -> TRIAL, frames to shadow, drivectl holds
 *      verdict REJECT, sender rolls back to v1 -> quarantine ends, frames flow
 *   B  v1 steady, then v3 appears    -> TRIAL; verdict ACCEPT -> v3 validated
 *   C  MONOLITHIC                    -> v2 frames go straight to drivectl
 */
#include <stdio.h>
#include <string.h>
#include "frame.h"
#include "tbmsim.h"
#include "fwpolicy.h"

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("  FAIL: %s\n", msg); fails++; } else printf("  ok:   %s\n", msg); } while (0)

typedef struct { tbmsim_t sim; frame_dec_t dec; uint64_t ms; } src_t;

static void src_start(src_t *s, int ver, uint64_t ms) { tbmsim_init(&s->sim, ver, ms); frame_dec_init(&s->dec); s->ms = ms; }

/* run the sender for 'dur_ms', feed fwpol, count routes */
static void run(src_t *s, fwpol_t *p, uint64_t dur_ms, unsigned cnt[3])
{
    cnt[0] = cnt[1] = cnt[2] = 0;
    uint64_t end = s->ms + dur_ms;
    for (; s->ms < end; s->ms += 10) {
        frame_t out[16];
        int n = tbmsim_poll(&s->sim, s->ms, out, 16);
        for (int i = 0; i < n; i++) {
            uint8_t w[FRAME_MAX_WIRE]; size_t len = frame_encode(&out[i], w);
            frame_t f;
            for (size_t k = 0; k < len; k++)
                if (frame_dec_byte(&s->dec, w[k], &f)) cnt[fwpol_ingest(p, &f)]++;
        }
    }
}

int main(void)
{
    unsigned c[3];
    fwpol_t p; src_t s;

    printf("A: v1 -> v2 update, rejected, rolled back\n");
    fwpol_init(&p, 0); src_start(&s, 1, 0);
    run(&s, &p, 3000, c);
    CHECK(p.mode == FW_NORMAL && p.validated.valid && p.validated.major == 1, "v1 learned as validated, NORMAL");
    CHECK(c[RT_DRIVE] > 0 && c[RT_SHADOW] == 0 && c[RT_DROP] == 0, "v1 frames all go to drivectl");
    CHECK(!fwpol_safe_defaults(&p), "no safe-default hold while v1");

    src_start(&s, 2, s.ms);                                       /* OTA: sender now v2/slot B */
    run(&s, &p, 3000, c);
    CHECK(p.mode == FW_TRIAL && p.candidate.major == 2 && p.candidate.slot == 1, "v2 identity -> TRIAL, candidate 2.0/B");
    CHECK(p.trial_started == 1, "trial_started flag raised once for the firewall to notify verdictd");
    p.trial_started = 0;
    CHECK(c[RT_DRIVE] == 0 && c[RT_SHADOW] > 0, "ZERO v2 frames reach drivectl, all go to shadow");
    CHECK(fwpol_safe_defaults(&p), "drivectl told to hold last validated command");

    fwpol_set_mode(&p, FW_NORMAL, ver_make(2, 0, 1), VERDICT_REJECT);
    run(&s, &p, 2000, c);
    CHECK(c[RT_DRIVE] == 0 && c[RT_DROP] > 0, "after REJECT: v2 frames quarantined (dropped)");
    CHECK(fwpol_safe_defaults(&p) && p.mode == FW_NORMAL && !p.trial_started, "still holding, no new trial for the rejected version");

    src_start(&s, 1, s.ms);                                       /* ROLLBACK to v1 */
    run(&s, &p, 2000, c);
    CHECK(c[RT_DRIVE] > 0 && c[RT_DROP] == 0 && !fwpol_safe_defaults(&p), "after rollback: v1 frames flow again");
    CHECK(!p.rejected.valid, "rejected marker cleared once back on validated version");

    printf("B: v1 -> v3 update, accepted\n");
    src_start(&s, 3, s.ms);
    run(&s, &p, 1000, c);
    CHECK(p.mode == FW_TRIAL && p.candidate.major == 3, "v3 -> TRIAL");
    fwpol_set_mode(&p, FW_ACTIVE_NEW, ver_make(3, 0, 1), VERDICT_ACCEPT);
    run(&s, &p, 2000, c);
    CHECK(c[RT_DRIVE] > 0 && c[RT_SHADOW] == 0, "after ACCEPT: v3 frames reach drivectl");
    CHECK(p.validated.major == 3 && !fwpol_safe_defaults(&p), "v3 is the new validated version");
    fwpol_set_mode(&p, FW_NORMAL, ver_make(3, 0, 1), VERDICT_NONE);
    run(&s, &p, 1000, c);
    CHECK(c[RT_DRIVE] > 0 && c[RT_DROP] == 0, "NORMAL after ACTIVE_NEW keeps v3 flowing");

    printf("C: candidate withdrawn before verdict\n");
    fwpol_init(&p, 0); src_start(&s, 1, 0); run(&s, &p, 1000, c);
    src_start(&s, 2, s.ms); run(&s, &p, 500, c);
    CHECK(p.mode == FW_TRIAL, "v2 -> TRIAL");
    src_start(&s, 1, s.ms); run(&s, &p, 500, c);
    CHECK(p.mode == FW_NORMAL && p.withdrawn == 1 && c[RT_DRIVE] > 0, "sender back on v1 -> NORMAL, withdrawn flagged");

    printf("D: MONOLITHIC baseline = no guard\n");
    fwpol_init(&p, 1); src_start(&s, 2, 0);
    run(&s, &p, 3000, c);
    CHECK(c[RT_DRIVE] > 0 && c[RT_SHADOW] == 0 && p.mode == FW_NORMAL && !fwpol_safe_defaults(&p),
          "v2 traffic goes straight to drivectl (today's vehicle)");

    printf("%s\n", fails ? "FWPOLICY TEST FAILED" : "FWPOLICY TEST PASSED");
    return fails ? 1 : 0;
}
