#include <string.h>
#include "fwpolicy.h"

void fwpol_init(fwpol_t *p, int monolithic)
{
    memset(p, 0, sizeof *p);
    p->mode = FW_NORMAL;
    p->monolithic = monolithic;
}

route_t fwpol_ingest(fwpol_t *p, const frame_t *f)
{
    if (p->monolithic) { p->n_drive++; return RT_DRIVE; }

    if (f->id == ID_TBM_HEARTBEAT && f->len >= HB_LEN) {
        p->cur = ver_make(f->data[0], f->data[1], f->data[7]);
        if (!p->validated.valid) p->validated = p->cur;           /* first contact */

        if (ver_eq(p->cur, p->validated)) {
            p->rejected.valid = 0;                                /* back on known-good */
            if (p->mode == FW_TRIAL) {                            /* candidate withdrawn */
                p->mode = FW_NORMAL; p->candidate.valid = 0; p->withdrawn = 1;
            }
        } else if (p->mode == FW_NORMAL && !ver_eq(p->cur, p->rejected)) {
            p->mode = FW_TRIAL;                                   /* new identity: quarantine */
            p->candidate = p->cur;
            p->trial_started = 1;
        }
    }

    if (p->mode == FW_TRIAL) { p->n_shadow++; return RT_SHADOW; }

    /* NORMAL and ACTIVE_NEW: only the validated identity reaches drivectl */
    if (!p->cur.valid || ver_eq(p->cur, p->validated)) { p->n_drive++; return RT_DRIVE; }
    p->n_drop++;
    return RT_DROP;
}

void fwpol_set_mode(fwpol_t *p, fw_mode_t mode, ver_t v, int verdict)
{
    if (verdict == VERDICT_ACCEPT && v.valid) {
        p->validated = v;
        p->candidate.valid = 0;
        p->rejected.valid = 0;
    } else if (verdict == VERDICT_REJECT && v.valid) {
        p->rejected = v;
        p->candidate.valid = 0;
    }
    p->mode = mode;
}

int fwpol_safe_defaults(const fwpol_t *p)
{
    if (p->monolithic) return 0;
    if (p->mode == FW_TRIAL) return 1;
    return p->cur.valid && !ver_eq(p->cur, p->validated);          /* quarantined sender */
}
