/*
 * contract_test.c - host test of the contract checker (rules + ML).
 * Baseline = 12 s of validated v1 traffic, then 8 s of each candidate.
 *   v1 -> pass   v3 -> pass   v2 -> R2 (frame 2 missing)
 *   v4 -> R4/R5 (dangerous values, no crash)   v5 -> ML only (no rule broken)
 */
#include <stdio.h>
#include <string.h>
#include "frame.h"
#include "tbmsim.h"
#include "contract.h"

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("  FAIL: %s\n", msg); fails++; } else printf("  ok:   %s\n", msg); } while (0)

static void feed(contract_t *ct, int ver, int phase, uint64_t *ms, uint64_t dur)
{
    tbmsim_t s; tbmsim_init(&s, ver, *ms);
    frame_dec_t d; frame_dec_init(&d);
    uint64_t end = *ms + dur;
    for (; *ms < end; *ms += 10) {
        frame_t out[16];
        int n = tbmsim_poll(&s, *ms, out, 16);
        for (int i = 0; i < n; i++) {
            uint8_t w[FRAME_MAX_WIRE]; size_t len = frame_encode(&out[i], w);
            frame_t f;
            for (size_t k = 0; k < len; k++)
                if (frame_dec_byte(&d, w[k], &f)) { f.t_ns = *ms * 1000000ull; f.phase = (uint8_t)phase; ct_feed(ct, &f); }
        }
    }
}

static ct_result_t trial(int ver)
{
    contract_t ct; ct_init(&ct, 5);
    uint64_t ms = 0;
    feed(&ct, 1, 0, &ms, 12000);                   /* validated baseline */
    feed(&ct, ver, 1, &ms, 8000);                  /* candidate in trial */
    ct_result_t r; ct_result(&ct, &r);
    printf("  v%d: ok=%d hard=%d ml_fail=%d windows=%u anom=%u worst_z=%.1f | %s\n",
           ver, r.ok, r.hard, r.ml_fail, r.cand_windows, r.anom_windows, r.worst_z, r.reason);
    return r;
}

int main(void)
{
    ct_result_t r;
    printf("v1 as candidate (identical to baseline)\n");
    r = trial(1); CHECK(r.ok && r.trained, "passes, ML trained");
    printf("v3 (good update)\n");
    r = trial(3); CHECK(r.ok, "passes");
    printf("v2 (drops frame 2)\n");
    r = trial(2); CHECK(r.hard && !r.ok && strstr(r.reason, "R2"), "hard fail on R2 (command incomplete)");
    printf("v4 (dangerous values, no crash)\n");
    r = trial(4); CHECK(r.hard && !r.ok && (strstr(r.reason, "R4") || strstr(r.reason, "R5")), "hard fail on R4/R5");
    printf("v5 (traffic drift, every value legal)\n");
    r = trial(5); CHECK(!r.hard && r.ml_fail && !r.ok, "no rule broken, ML flags it");

    printf("untrained baseline: rules still work, ML abstains\n");
    { contract_t ct; ct_init(&ct, 5); uint64_t ms = 0;
      feed(&ct, 1, 0, &ms, 2000); feed(&ct, 5, 1, &ms, 8000); ct_result(&ct, &r);
      CHECK(!r.trained && !r.ml_fail && r.ok, "v5 passes only because the model has no baseline yet (reported as such)"); }

    printf("%s\n", fails ? "CONTRACT TEST FAILED" : "CONTRACT TEST PASSED");
    return fails ? 1 : 0;
}
