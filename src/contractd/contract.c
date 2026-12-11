#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include "contract.h"

#define Z_LIMIT 6.0
static const char *FEAT[CT_NF] = { "heartbeat rate", "conn-status rate", "command-frame rate",
                                   "total frame rate", "heartbeat max gap", "speed-field volatility" };
static const double FLOOR[CT_NF] = { 1.0, 1.0, 1.5, 3.0, 25.0, 5.0 };   /* minimum std per feature */

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static void viol(contract_t *c, const char *fmt, ...)
{
    va_list ap;
    if (c->c.n_hard < 2) {
        va_start(ap, fmt);
        vsnprintf(c->c.first[c->c.n_hard], sizeof c->c.first[0], fmt, ap);
        va_end(ap);
    }
    c->c.n_hard++;
}

static int id_slot(uint16_t id)
{
    switch (id) {
    case ID_TBM_HEARTBEAT: return 0;
    case ID_CONN_STATUS:   return 1;
    case ID_REMOTE_CMD:    return 2;
    case ID_UPDATE_STATUS: return 3;
    default:               return -1;
    }
}

void ct_init(contract_t *c, int min_base_windows)
{
    memset(c, 0, sizeof *c);
    c->min_base = min_base_windows;
    c->skip_first = 1;
    c->c.last_target = -1;
}

static void cand_reset(contract_t *c)
{
    memset(&c->c, 0, sizeof c->c);
    c->c.last_target = c->b_target_valid ? (int)c->b_last_target : -1;
}

static void win_reset(contract_t *c)
{
    c->have_win = 0;
    c->w_hb = c->w_cs = c->w_rc = c->w_tot = c->w_csvol_n = 0;
    c->w_last_hb = 0; c->w_hbgap_ms = 0; c->w_csvol_sum = 0; c->w_have_cs = 0;
}

static double stdev(const contract_t *c, int k)
{
    double sd = c->b_n > 1 ? sqrt(c->b_m2[k] / (double)(c->b_n - 1)) : 0.0;
    double fl = 0.15 * fabs(c->b_mean[k]);
    if (sd < FLOOR[k]) sd = FLOOR[k];
    if (sd < fl) sd = fl;
    return sd;
}

static void close_window(contract_t *c)
{
    double F[CT_NF] = { c->w_hb, c->w_cs, c->w_rc, c->w_tot, c->w_hbgap_ms,
                        c->w_csvol_n ? c->w_csvol_sum / (double)c->w_csvol_n : 0.0 };
    if (c->cur_phase == 0) {
        if (c->skip_first) { c->skip_first = 0; return; }
        c->b_n++;
        for (int k = 0; k < CT_NF; k++) {
            double d = F[k] - c->b_mean[k];
            c->b_mean[k] += d / (double)c->b_n;
            c->b_m2[k] += d * (F[k] - c->b_mean[k]);
        }
    } else if ((int)c->b_n >= c->min_base) {
        double worst = 0; int wf = 0;
        for (int k = 0; k < CT_NF; k++) {
            double z = fabs(F[k] - c->b_mean[k]) / stdev(c, k);
            if (z > worst) { worst = z; wf = k; }
        }
        c->c.windows++;
        if (worst > Z_LIMIT) c->c.anom++;
        if (worst > c->c.worst_z) { c->c.worst_z = worst; c->c.worst_feat = wf; }
    }
}

static void check_command(contract_t *c)
{
    const uint8_t *m = c->c.cmd_buf;
    unsigned n = c->c.cmd_n;
    unsigned mode = m[4], eco = m[5], limit = le16(&m[6]);
    unsigned target = le16(&m[8]), accel = le16(&m[10]), flags = m[12];
    unsigned profile = m[16], torque = m[17];

    if (target > 120)               viol(c, "R4 cmd#%u target_rpm=%u exceeds 120", n, target);
    if (accel > 100)                viol(c, "R4 cmd#%u accel_rpm_s=%u exceeds 100", n, accel);
    if (profile < 1 || profile > 3) viol(c, "R4 cmd#%u profile_id=%u not in 1..3", n, profile);
    if (torque > 100)               viol(c, "R4 cmd#%u torque_pct=%u exceeds 100", n, torque);
    if (mode > 2 || eco > 1 || limit > 200 || (flags & 0xFE))
                                    viol(c, "R4 cmd#%u mode/eco/limit/flags out of range", n);
    for (int i = 13; i <= 15; i++) if (m[i]) { viol(c, "R6 cmd#%u reserved byte non-zero", n); break; }
    for (int i = 18; i <= 23; i++) if (m[i]) { viol(c, "R6 cmd#%u reserved byte non-zero", n); break; }
    for (int i = 28; i <= 31; i++) if (m[i]) { viol(c, "R6 cmd#%u reserved byte non-zero", n); break; }

    if (c->c.last_target >= 0) {
        int step = (int)target - c->c.last_target;
        if (step < 0) step = -step;
        if (step > 40) viol(c, "R5 cmd#%u target step %d -> %u rpm exceeds 40 rpm", n, c->c.last_target, target);
    }
    c->c.last_target = (int)target;
}

static void rule_remote_cmd(contract_t *c, const frame_t *f)
{
    unsigned idx = MF_INDEX(f->mf), total = MF_TOTAL(f->mf);
    if (f->len != RC_LEN || total != RC_FRAMES || idx >= RC_FRAMES) {
        viol(c, "R8 malformed command frame (len=%u mf=0x%02X)", f->len, f->mf);
        return;
    }
    if (idx == 0) {
        if (c->c.cmd_expect > 0)
            viol(c, "R2 cmd#%u incomplete: frame %d never arrived", c->c.cmd_n, c->c.cmd_expect);
        c->c.cmd_n++;
        c->c.cmd_expect = 1;
        memset(c->c.cmd_buf, 0, sizeof c->c.cmd_buf);
        memcpy(c->c.cmd_buf, f->data, RC_LEN);
        if (c->c.last_cmd_ns) {
            double dt = (double)(f->t_ns - c->c.last_cmd_ns) / 1e9;
            if (dt < 0.5 || dt > 5.0) viol(c, "R3 command period %.2f s outside 0.5..5 s", dt);
        }
        c->c.last_cmd_ns = f->t_ns;
        return;
    }
    if (c->c.cmd_expect == 0 || (int)idx != c->c.cmd_expect) {
        viol(c, "R2 cmd#%u incomplete: frame %d missing (got frame %u)",
             c->c.cmd_n, c->c.cmd_expect ? c->c.cmd_expect : 0, idx);
        c->c.cmd_expect = 0;
        return;
    }
    memcpy(&c->c.cmd_buf[idx * RC_LEN], f->data, RC_LEN);
    c->c.cmd_expect++;
    if (idx == RC_FRAMES - 1) { check_command(c); c->c.cmd_expect = 0; }
}

static void rules(contract_t *c, const frame_t *f)
{
    int slot = id_slot(f->id);
    c->c.frames++;
    if (!c->c.first_any_ns) c->c.first_any_ns = f->t_ns;
    c->c.last_any_ns = f->t_ns;
    if (slot < 0) { viol(c, "R8 unknown frame id 0x%03X", f->id); return; }

    if (c->c.seq_valid[slot] && (uint8_t)(f->seq - c->c.last_seq[slot]) != 1) c->c.seqgap++;
    c->c.last_seq[slot] = f->seq; c->c.seq_valid[slot] = 1;

    switch (f->id) {
    case ID_TBM_HEARTBEAT:
        if (f->len != HB_LEN) { viol(c, "R8 heartbeat length %u", f->len); break; }
        if (c->c.last_hb_ns) {
            double dt = (double)(f->t_ns - c->c.last_hb_ns) / 1e6;
            if (dt > 500.0 || dt < 20.0) c->c.hb_bad++;
        }
        c->c.last_hb_ns = f->t_ns;
        {
            ver_t v = ver_make(f->data[0], f->data[1], f->data[7]);
            if (!c->c.ver.valid) c->c.ver = v;
            else if (!ver_eq(v, c->c.ver)) viol(c, "R7 firmware identity changed during trial");
        }
        break;
    case ID_CONN_STATUS:
        if (f->len != CS_LEN) viol(c, "R8 conn-status length %u", f->len);
        else if (f->data[2] > 100 || f->data[3] > 1) viol(c, "R8 conn-status field out of range");
        break;
    case ID_UPDATE_STATUS:
        if (f->len != US_LEN) viol(c, "R8 update-status length %u", f->len);
        else if (f->data[0] > UPD_COMMITTED) viol(c, "R8 update-status state out of range");
        break;
    case ID_REMOTE_CMD:
        rule_remote_cmd(c, f);
        break;
    }
}

void ct_feed(contract_t *c, const frame_t *f)
{
    int phase = f->phase ? 1 : 0;
    if (!c->started || phase != c->cur_phase) {
        c->started = 1; c->cur_phase = phase;
        win_reset(c);                                   /* drop the partial window */
        if (phase == 1) cand_reset(c);                  /* new trial */
    }

    if (c->have_win && f->t_ns - c->win_start >= 1000000000ull) {
        close_window(c);
        win_reset(c);
    }
    if (!c->have_win) { c->have_win = 1; c->win_start = f->t_ns; }

    c->w_tot++;
    switch (f->id) {
    case ID_TBM_HEARTBEAT:
        c->w_hb++;
        if (c->w_last_hb) {
            double g = (double)(f->t_ns - c->w_last_hb) / 1e6;
            if (g > c->w_hbgap_ms) c->w_hbgap_ms = g;
        }
        c->w_last_hb = f->t_ns;
        break;
    case ID_CONN_STATUS:
        c->w_cs++;
        if (f->len >= 2) {
            uint16_t g = le16(f->data);
            if (c->w_have_cs) { c->w_csvol_sum += g > c->w_last_gps ? g - c->w_last_gps : c->w_last_gps - g; c->w_csvol_n++; }
            c->w_last_gps = g; c->w_have_cs = 1;
        }
        break;
    case ID_REMOTE_CMD:
        c->w_rc++;
        break;
    }

    if (phase == 1) rules(c, f);
    else if (f->id == ID_REMOTE_CMD && MF_INDEX(f->mf) == 1 && f->len >= 2) {
        c->b_last_target = le16(f->data); c->b_target_valid = 1;    /* last validated target speed */
    }
}

void ct_result(const contract_t *c, ct_result_t *r)
{
    memset(r, 0, sizeof *r);
    r->trained = (int)c->b_n >= c->min_base;
    r->base_windows = c->b_n;
    r->cand_windows = c->c.windows;
    r->anom_windows = c->c.anom;
    r->worst_z = c->c.worst_z;
    /* R1: a heartbeat that STOPS never produces a late interval, so check the
     * silence against the newest candidate frame (other ids keep arriving). */
    uint32_t hb_bad = c->c.hb_bad;
    {
        uint64_t ref = c->c.last_hb_ns ? c->c.last_hb_ns : c->c.first_any_ns;
        if (ref && c->c.last_any_ns > ref && (c->c.last_any_ns - ref) > 500000000ull) hb_bad += 3;
    }
    r->n_viol = c->c.n_hard + (hb_bad > 2) + (c->c.seqgap > 1 + c->c.frames / 100);

    int soft_hb  = hb_bad > 2;
    int soft_seq = c->c.seqgap > 1 + c->c.frames / 100;
    r->hard = c->c.n_hard > 0 || soft_hb || soft_seq;
    r->ml_fail = r->trained && c->c.windows >= 2 && c->c.anom >= 2 && c->c.anom * 10 >= c->c.windows * 2;   /* >=2 windows and >=20%: catches bursts */
    r->ok = !r->hard && !r->ml_fail;

    if (c->c.n_hard > 0) {
        if (c->c.n_hard > 1 && c->c.first[1][0])
            snprintf(r->reason, sizeof r->reason, "%.52s; %.52s (+%u more)", c->c.first[0], c->c.first[1], c->c.n_hard - 2);
        else
            snprintf(r->reason, sizeof r->reason, "%s", c->c.first[0]);
    } else if (soft_hb) {
        snprintf(r->reason, sizeof r->reason, "R1 heartbeat cadence broken (%u bad intervals)", hb_bad);
    } else if (soft_seq) {
        snprintf(r->reason, sizeof r->reason, "sequence gaps: %u lost frames of %u", c->c.seqgap, c->c.frames);
    } else if (r->ml_fail) {
        snprintf(r->reason, sizeof r->reason, "ML anomaly: %u of %u windows abnormal, worst %s z=%.1f",
                 c->c.anom, c->c.windows, FEAT[c->c.worst_feat], c->c.worst_z);
    } else if (!r->trained) {
        snprintf(r->reason, sizeof r->reason, "rules ok; ML baseline not ready (%u of %d windows)", c->b_n, c->min_base);
    } else {
        snprintf(r->reason, sizeof r->reason, "rules ok; ML %u of %u windows anomalous (baseline %u windows)",
                 c->c.anom, c->c.windows, c->b_n);
    }
}
