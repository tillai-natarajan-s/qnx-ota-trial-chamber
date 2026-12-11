/*
 * contract - the behaviour contract for telematics traffic (pure C, no QNX calls,
 * unit-tested on the host).
 *
 * Two independent layers, both working on RAW FRAMES (never through librx, so
 * a receiver defect cannot blind the checker):
 *
 *  1. RULES (hard):  protocol and safety limits the receiver relies on.
 *       R1 heartbeat cadence        R5 target-speed step vs last command
 *       R2 remote-command complete  R6 (reserved bytes must be zero)
 *       R3 command period           R7 firmware identity stable in the trial
 *       R4 value bounds             R8 known ids, correct lengths, field ranges
 *  2. ML (statistical): learns what NORMAL traffic looks like on this vehicle
 *       from the validated version (per 1-second window: message rates, heartbeat
 *       gap, speed-field volatility) with an online Gaussian model (Welford
 *       mean / variance). A candidate window is anomalous when any feature is
 *       more than 6 standard deviations from normal. Catches drift that breaks
 *       no explicit rule. Needs a baseline of a few windows first.
 *
 * Frames carry f->phase: 0 = validated traffic (trains the baseline),
 *                        1 = candidate traffic (checked).
 */
#ifndef CONTRACT_H
#define CONTRACT_H
#include "proto.h"
#include "fwpolicy.h"

#define CT_NF 6

typedef struct {
    /* baseline model */
    uint32_t b_n;
    double   b_mean[CT_NF], b_m2[CT_NF];
    int      b_target_valid;
    uint16_t b_last_target;
    int      skip_first;

    /* current 1-second window */
    int      started, cur_phase, have_win;
    uint64_t win_start;
    uint32_t w_hb, w_cs, w_rc, w_tot, w_csvol_n;
    uint64_t w_last_hb;
    double   w_hbgap_ms, w_csvol_sum;
    int      w_have_cs;
    uint16_t w_last_gps;

    /* candidate (reset at every phase 0 -> 1 transition) */
    struct {
        uint32_t frames, seqgap, hb_bad, n_hard;
        uint32_t windows, anom;
        double   worst_z;
        int      worst_feat;
        uint64_t last_hb_ns, last_cmd_ns, first_any_ns, last_any_ns;
        uint8_t  last_seq[4]; int seq_valid[4];
        int      cmd_expect;           /* 0 = no command in progress, else next frame index */
        uint32_t cmd_n;
        uint8_t  cmd_buf[RC_FRAMES * RC_LEN];
        int      last_target;          /* -1 = unknown */
        ver_t    ver;
        char     first[2][100];
    } c;

    int min_base;
} contract_t;

typedef struct {
    int      ok, hard, ml_fail, trained;
    uint32_t n_viol, cand_windows, anom_windows, base_windows;
    double   worst_z;
    char     reason[128];
} ct_result_t;

void ct_init(contract_t *c, int min_base_windows);
void ct_feed(contract_t *c, const frame_t *f);
void ct_result(const contract_t *c, ct_result_t *r);

#endif
