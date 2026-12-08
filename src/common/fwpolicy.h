/*
 * fwpolicy - pure routing/mode policy of the firewall (no QNX calls, so it is
 * unit-tested on the host with gcc).
 *
 * The firewall learns the telematics firmware identity from heartbeats (0x100:
 * ver_major, ver_minor, slot). Rules:
 *   - first heartbeat seen  -> that identity is the VALIDATED version
 *   - a different identity appears while NORMAL -> enter TRIAL, candidate = it
 *   - TRIAL        : every frame goes to the shadow chamber, NONE to drivectl
 *                    (drivectl is told to hold its last validated command)
 *   - NORMAL       : validated-version frames go to drivectl; anything else is
 *                    quarantined (dropped) - e.g. a version that was rejected
 *   - verdict ACCEPT -> candidate becomes validated (ACTIVE_NEW, then NORMAL)
 *   - verdict REJECT -> candidate is remembered as rejected; stays quarantined
 *                       until the sender is back on the validated version
 * Frames are attributed to the identity of the most recent heartbeat. The
 * telematics firmware must send a heartbeat first after (re)boot.
 */
#ifndef FWPOLICY_H
#define FWPOLICY_H
#include "proto.h"

typedef struct { uint8_t major, minor, slot, valid; } ver_t;
typedef enum { RT_DROP = 0, RT_DRIVE, RT_SHADOW } route_t;

enum { VERDICT_NONE = 0, VERDICT_ACCEPT = 1, VERDICT_REJECT = 2 };

typedef struct {
    fw_mode_t mode;
    ver_t     cur;          /* identity from the latest heartbeat */
    ver_t     validated;
    ver_t     candidate;
    ver_t     rejected;
    uint32_t  n_drive, n_shadow, n_drop;
    int       trial_started;   /* set when ingest enters TRIAL; caller clears */
    int       withdrawn;       /* set when a candidate vanished before its verdict */
    int       monolithic;      /* 1 = baseline: no guard at all */
} fwpol_t;

static inline int ver_eq(ver_t a, ver_t b)
{
    return a.valid && b.valid && a.major == b.major && a.minor == b.minor && a.slot == b.slot;
}
static inline ver_t ver_make(uint8_t major, uint8_t minor, uint8_t slot)
{
    ver_t v; v.major = major; v.minor = minor; v.slot = slot; v.valid = 1; return v;
}

void    fwpol_init(fwpol_t *p, int monolithic);
route_t fwpol_ingest(fwpol_t *p, const frame_t *f);
void    fwpol_set_mode(fwpol_t *p, fw_mode_t mode, ver_t v, int verdict);
/* 1 = drivectl must hold its last validated command and ignore new traffic */
int     fwpol_safe_defaults(const fwpol_t *p);

#endif
