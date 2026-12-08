/*
 * record - trial recorder for the evidence daemon (pure C, host-tested).
 * Collects one trial: lifecycle events, wheel samples, verdict, and builds the
 * evidence bundle (JSON) that is hashed, HMAC-signed and sent to the OEM server.
 */
#ifndef RECORD_H
#define RECORD_H
#include <stdint.h>
#include <stddef.h>

#define REC_MAX_EV   48
#define REC_MAX_SMP  160
#define REC_PRE      12

typedef struct { uint64_t t_ms; char kind[16]; char text[200]; } rec_ev_t;
typedef struct { uint64_t t_ms; float rpm; uint8_t safe; uint16_t cmd_age_ms; } rec_smp_t;

typedef struct {
    char     vehicle[32];
    /* rolling pre-trial context */
    rec_ev_t pre_ev[REC_PRE];  int npre_ev;
    rec_smp_t pre_smp[REC_PRE]; int npre_smp;

    /* current trial */
    int      active, closing, verdict_set;
    uint32_t trial_no;
    uint64_t trial_id;               /* unique: wall-clock seconds at start */
    char     started_utc[24];
    char     candidate[16], validated[16];
    uint64_t t_start, t_verdict, close_at;
    rec_ev_t ev[REC_MAX_EV];   int nev;
    rec_smp_t smp[REC_MAX_SMP]; int nsmp;
    int      accept, signal;
    uint32_t frames, cmds_ok, trial_ms;
    char     reason[160], contract[160];
} rec_t;

void rec_init(rec_t *r, const char *vehicle);
void rec_event(rec_t *r, uint64_t t_ms, const char *kind, const char *text);
void rec_sample(rec_t *r, uint64_t t_ms, float rpm, int safe, unsigned cmd_age_ms);
void rec_start(rec_t *r, uint64_t t_ms, uint64_t trial_id, const char *utc, const char *cand, const char *validated);
void rec_verdict(rec_t *r, uint64_t t_ms, int accept, int signal, uint32_t frames, uint32_t cmds_ok,
                 uint32_t trial_ms, const char *reason, const char *contract, unsigned post_ms);
/* 1 when the post-verdict window is over and the bundle should be built */
int  rec_due(const rec_t *r, uint64_t t_ms);
/* build the bundle JSON into buf; returns length, or -1 if it did not fit. Ends the trial. */
int  rec_build(rec_t *r, char *buf, size_t len);

/* JSON string escape helper (writes at most n-1 chars + NUL) */
void json_esc(char *dst, size_t n, const char *src);

#endif
