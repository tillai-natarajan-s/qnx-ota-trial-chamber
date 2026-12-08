#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "record.h"

void json_esc(char *dst, size_t n, const char *src)
{
    size_t o = 0;
    for (; src && *src && o + 7 < n; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') { dst[o++] = '\\'; dst[o++] = (char)c; }
        else if (c < 0x20) o += (size_t)snprintf(dst + o, n - o, "\\u%04x", c);
        else dst[o++] = (char)c;
    }
    dst[o] = 0;
}

void rec_init(rec_t *r, const char *vehicle)
{
    memset(r, 0, sizeof *r);
    snprintf(r->vehicle, sizeof r->vehicle, "%s", vehicle);
}

static void put_ev(rec_ev_t *e, uint64_t t, const char *kind, const char *text)
{
    e->t_ms = t;
    snprintf(e->kind, sizeof e->kind, "%s", kind);
    snprintf(e->text, sizeof e->text, "%s", text ? text : "");
}

void rec_event(rec_t *r, uint64_t t, const char *kind, const char *text)
{
    if (r->active || r->closing) {
        if (r->nev < REC_MAX_EV) put_ev(&r->ev[r->nev++], t, kind, text);
        return;
    }
    if (r->npre_ev == REC_PRE) { memmove(r->pre_ev, r->pre_ev + 1, sizeof r->pre_ev[0] * (REC_PRE - 1)); r->npre_ev--; }
    put_ev(&r->pre_ev[r->npre_ev++], t, kind, text);
}

void rec_sample(rec_t *r, uint64_t t, float rpm, int safe, unsigned cmd_age_ms)
{
    rec_smp_t s = { t, rpm, (uint8_t)(safe != 0), (uint16_t)(cmd_age_ms > 65535 ? 65535 : cmd_age_ms) };
    if (r->active || r->closing) {
        if (r->nsmp < REC_MAX_SMP) r->smp[r->nsmp++] = s;
        return;
    }
    if (r->npre_smp == REC_PRE) { memmove(r->pre_smp, r->pre_smp + 1, sizeof s * (REC_PRE - 1)); r->npre_smp--; }
    r->pre_smp[r->npre_smp++] = s;
}

void rec_start(rec_t *r, uint64_t t, uint64_t trial_id, const char *utc, const char *cand, const char *validated)
{
    r->active = 1; r->closing = 0; r->verdict_set = 0;
    r->trial_no++; r->trial_id = trial_id; r->t_start = t;
    snprintf(r->started_utc, sizeof r->started_utc, "%s", utc);
    snprintf(r->candidate, sizeof r->candidate, "%s", cand);
    snprintf(r->validated, sizeof r->validated, "%s", validated);
    r->nev = 0; r->nsmp = 0;
    for (int i = 0; i < r->npre_ev; i++)                       /* context: events in the 5 s before */
        if (r->pre_ev[i].t_ms + 5000 >= t && r->nev < REC_MAX_EV) r->ev[r->nev++] = r->pre_ev[i];
    for (int i = 0; i < r->npre_smp; i++) r->smp[r->nsmp++] = r->pre_smp[i];
    r->npre_ev = 0; r->npre_smp = 0;
    r->accept = 0; r->signal = 0; r->frames = r->cmds_ok = r->trial_ms = 0;
    r->reason[0] = r->contract[0] = 0;
}

void rec_verdict(rec_t *r, uint64_t t, int accept, int signal, uint32_t frames, uint32_t cmds_ok,
                 uint32_t trial_ms, const char *reason, const char *contract, unsigned post_ms)
{
    if (!r->active) return;
    r->verdict_set = 1; r->accept = accept; r->signal = signal;
    r->frames = frames; r->cmds_ok = cmds_ok; r->trial_ms = trial_ms; r->t_verdict = t;
    snprintf(r->reason, sizeof r->reason, "%s", reason ? reason : "");
    snprintf(r->contract, sizeof r->contract, "%s", contract ? contract : "");
    r->active = 0; r->closing = 1; r->close_at = t + post_ms;
}

int rec_due(const rec_t *r, uint64_t t) { return r->closing && t >= r->close_at; }

#define ADD(...) do { int k_ = snprintf(buf + o, len - o, __VA_ARGS__); if (k_ < 0 || (size_t)k_ >= len - o) return -1; o += (size_t)k_; } while (0)

int rec_build(rec_t *r, char *buf, size_t len)
{
    size_t o = 0;
    char e1[400], e2[400];
    float mn = 1e9f, mx = 0, mn_trial = 1e9f;
    int safe = 0; unsigned age_max = 0;
    for (int i = 0; i < r->nsmp; i++) {
        rec_smp_t *s = &r->smp[i];
        if (s->rpm < mn) mn = s->rpm;
        if (s->rpm > mx) mx = s->rpm;
        if (s->t_ms >= r->t_start && s->t_ms <= r->t_verdict && s->rpm < mn_trial) mn_trial = s->rpm;
        if (s->safe) safe = 1;
        if (s->t_ms >= r->t_start && s->cmd_age_ms > age_max) age_max = s->cmd_age_ms;
    }
    if (!r->nsmp) mn = mn_trial = 0;
    if (mn_trial > 1e8f) mn_trial = mn;

    json_esc(e1, sizeof e1, r->reason);
    json_esc(e2, sizeof e2, r->contract);
    ADD("{\"schema\":\"otg.evidence/1\",\"vehicle\":\"%s\",\"trial_id\":%llu,\"trial_no\":%u,"
        "\"started_utc\":\"%s\",\"validated\":\"%s\",\"candidate\":\"%s\","
        "\"verdict\":\"%s\",\"reason\":\"%s\",\"contract\":\"%s\",\"shadow_signal\":%d,"
        "\"trial_ms\":%u,\"frames\":%u,\"cmds_ok\":%u,",
        r->vehicle, (unsigned long long)r->trial_id, r->trial_no, r->started_utc, r->validated, r->candidate,
        r->accept ? "ACCEPT" : "REJECT", e1, e2, r->signal, r->trial_ms, r->frames, r->cmds_ok);
    ADD("\"receiver\":{\"wheel_min_rpm\":%.1f,\"wheel_max_rpm\":%.1f,\"wheel_min_rpm_in_trial\":%.1f,"
        "\"safe_state_entered\":%s,\"max_cmd_age_ms_in_trial\":%u},",
        mn, mx, mn_trial, safe ? "true" : "false", age_max);
    ADD("\"timeline\":[");
    for (int i = 0; i < r->nev; i++) {
        json_esc(e1, sizeof e1, r->ev[i].text);
        ADD("%s{\"t\":%lld,\"kind\":\"%s\",\"text\":\"%s\"}", i ? "," : "",
            (long long)r->ev[i].t_ms - (long long)r->t_start, r->ev[i].kind, e1);
    }
    ADD("],\"wheel\":[");
    for (int i = 0; i < r->nsmp; i++)
        ADD("%s[%lld,%.1f,%u,%u]", i ? "," : "", (long long)r->smp[i].t_ms - (long long)r->t_start,
            r->smp[i].rpm, r->smp[i].safe, r->smp[i].cmd_age_ms);
    ADD("]}");
    r->closing = 0;
    r->nev = r->nsmp = 0;
    return (int)o;
}
