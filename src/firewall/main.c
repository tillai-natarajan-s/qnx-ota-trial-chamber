/*
 * firewall - frame firewall (report Section 9.5)
 *
 *   uart_gw --MT_FRAME_BATCH--> firewall <--MT_FW_PULL-- drivectl      (real path)
 *                                   |
 *                                   +--MT_FW_SHADOW--> shadow           (trial chamber)
 *
 * Routing and mode logic live in fwpolicy.c (unit-tested on the host).
 * NORMAL : validated-version frames -> drivectl queue.
 * TRIAL  : a new firmware identity appeared. ALL its frames go to the shadow
 *          chamber, none to drivectl; drivectl is told to hold its last
 *          validated command. verdictd is notified with a pulse.
 * verdictd ends the trial with MT_FW_SETMODE (ACCEPT -> ACTIVE_NEW, REJECT -> NORMAL
 * with the candidate quarantined).
 * Fail-safe: if verdictd is not running, a candidate simply stays quarantined.
 *
 * MONOLITHIC build: plain pass-through, no guard = today's vehicle.
 */
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "proto.h"
#include "ipc.h"
#include "fwpolicy.h"
#include "util.h"

#define QLEN  1024                     /* frames; ~3 s of traffic */
#define SQLEN 512
#define CQLEN 1024

typedef struct { frame_t *buf; unsigned len, head, tail, drops; } ring_t;

static frame_t dq_buf[QLEN], sq_buf[SQLEN], cq_buf[CQLEN];
static ring_t dq = { dq_buf, QLEN, 0, 0, 0 }, sq = { sq_buf, SQLEN, 0, 0, 0 }, cq = { cq_buf, CQLEN, 0, 0, 0 };

static void r_put(ring_t *r, const frame_t *f)
{
    unsigned nx = (r->head + 1) % r->len;
    if (nx == r->tail) { r->tail = (r->tail + 1) % r->len; r->drops++; }   /* drop oldest */
    r->buf[r->head] = *f; r->head = nx;
}
static int r_get(ring_t *r, frame_t *f)
{
    if (r->tail == r->head) return 0;
    *f = r->buf[r->tail]; r->tail = (r->tail + 1) % r->len;
    return 1;
}
static unsigned r_count(const ring_t *r) { return (r->head + r->len - r->tail) % r->len; }
static void r_clear(ring_t *r) { r->head = r->tail = 0; }

typedef union {
    struct _pulse pulse;
    uint16_t      type;
    msg_batch_t   batch;
    msg_pull_t    pull;
    msg_setmode_t setmode;
} fw_msg_t;

static fwpol_t pol;
static uint32_t in_frames, out_frames;
static int vd_coid = -1;
static int notify_pending;
static int notify_val;

static void notify_verdictd(void)
{
    if (!notify_pending) return;
    if (vd_coid == -1) vd_coid = name_open(NAME_VERDICT, 0);
    if (vd_coid == -1) return;                          /* try again on the next message */
    if (MsgSendPulse(vd_coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_FW_TRIAL, notify_val) == 0)
        notify_pending = 0;
    else { name_close(vd_coid); vd_coid = -1; }
}

static const char *mode_name(fw_mode_t m)
{
    return m == FW_NORMAL ? "NORMAL" : m == FW_TRIAL ? "TRIAL" : "ACTIVE_NEW";
}

int main(void)
{
    pin_to_cpus(0xEu);                                  /* cores 1-3 */
    if (set_sched(SCHED_FIFO, 50) == -1) perror("firewall: set_sched");

    name_attach_t *att = name_attach(NULL, NAME_FIREWALL, 0);
    if (!att) { perror("firewall: name_attach"); return 1; }
#ifdef MONOLITHIC
    fwpol_init(&pol, 1);
    LOG("firewall", "MONOLITHIC build: pass-through only, no guard");
#else
    fwpol_init(&pol, 0);
    LOG("firewall", "up, mode NORMAL (guarded: new firmware -> TRIAL)");
#endif

    static fw_msg_t msg;
    static reply_pull_t rep;
    static reply_status_t st;
    uint64_t last_stat = now_ms();

    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) { perror("MsgReceive"); continue; }

        if (rcvid == 0) {                                /* pulse */
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(msg.pulse.scoid);
            continue;
        }
        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) { MsgError(rcvid, ENOSYS); continue; }

        switch (msg.type) {
        case MT_FRAME_BATCH: {
            uint32_t n = msg.batch.n > BATCH_MAX ? BATCH_MAX : msg.batch.n;
            for (uint32_t i = 0; i < n; i++) {
                frame_t cf = msg.batch.f[i];
                switch (fwpol_ingest(&pol, &msg.batch.f[i])) {
                case RT_DRIVE:  r_put(&dq, &msg.batch.f[i]); cf.phase = 0; r_put(&cq, &cf); break;   /* contractd: validated traffic */
                case RT_SHADOW: r_put(&sq, &msg.batch.f[i]); cf.phase = 1; r_put(&cq, &cf); break;   /* contractd: candidate traffic */
                default: break;
                }
                if (pol.trial_started) {
                    pol.trial_started = 0;
                    r_clear(&dq);                        /* nothing stale reaches drivectl */
                    LOG("firewall", "NEW FIRMWARE v%u.%u slot %c -> TRIAL (frames diverted to shadow, drivectl holds last validated command)",
                        pol.candidate.major, pol.candidate.minor, pol.candidate.slot ? 'B' : 'A');
                    notify_pending = 1;
                    notify_val = VER_PACK(pol.candidate.major, pol.candidate.minor, pol.candidate.slot);
                }
                if (pol.withdrawn) {
                    pol.withdrawn = 0;
                    LOG("firewall", "candidate withdrawn before verdict, back to NORMAL");
                    r_clear(&sq);
                }
            }
            in_frames += n;
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        }
        case MT_FW_PULL: {
            uint32_t max = msg.pull.max ? msg.pull.max : BATCH_MAX;
            if (max > BATCH_MAX) max = BATCH_MAX;
            rep.n = 0; rep.mode = pol.mode; rep.safe_defaults = (uint32_t)fwpol_safe_defaults(&pol);
            while (rep.n < max && r_get(&dq, &rep.f[rep.n])) rep.n++;
            out_frames += rep.n;
            MsgReply(rcvid, EOK, &rep, offsetof(reply_pull_t, f) + rep.n * sizeof(frame_t));
            break;
        }
        case MT_FW_SHADOW: {                              /* trial chamber pulls its copy */
            uint32_t max = msg.pull.max ? msg.pull.max : BATCH_MAX;
            if (max > BATCH_MAX) max = BATCH_MAX;
            rep.n = 0; rep.mode = pol.mode; rep.safe_defaults = 0;
            while (rep.n < max && r_get(&sq, &rep.f[rep.n])) rep.n++;
            MsgReply(rcvid, EOK, &rep, offsetof(reply_pull_t, f) + rep.n * sizeof(frame_t));
            break;
        }
        case MT_FW_CONTRACT: {                            /* contract checker pulls its observer copy */
            uint32_t max = msg.pull.max ? msg.pull.max : BATCH_MAX;
            if (max > BATCH_MAX) max = BATCH_MAX;
            rep.n = 0; rep.mode = pol.mode; rep.safe_defaults = 0;
            while (rep.n < max && r_get(&cq, &rep.f[rep.n])) rep.n++;
            MsgReply(rcvid, EOK, &rep, offsetof(reply_pull_t, f) + rep.n * sizeof(frame_t));
            break;
        }
        case MT_FW_SETMODE: {
            ver_t v = ver_make(msg.setmode.vmajor, msg.setmode.vminor, msg.setmode.vslot);
            fw_mode_t old = pol.mode;
            fwpol_set_mode(&pol, (fw_mode_t)msg.setmode.mode, v, msg.setmode.verdict);
            if (pol.mode != FW_TRIAL) r_clear(&sq);
            LOG("firewall", "mode %s -> %s%s", mode_name(old), mode_name(pol.mode),
                msg.setmode.verdict == VERDICT_ACCEPT ? " (candidate ACCEPTED, now validated)" :
                msg.setmode.verdict == VERDICT_REJECT ? " (candidate REJECTED, quarantined)" : "");
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        }
        case MT_FW_STATUS:
            memset(&st, 0, sizeof st);
            st.mode = pol.mode;
            st.validated[0] = pol.validated.major; st.validated[1] = pol.validated.minor;
            st.validated[2] = pol.validated.slot;  st.validated[3] = pol.validated.valid;
            st.candidate[0] = pol.candidate.major; st.candidate[1] = pol.candidate.minor;
            st.candidate[2] = pol.candidate.slot;  st.candidate[3] = pol.candidate.valid;
            st.rejected[0]  = pol.rejected.major;  st.rejected[1]  = pol.rejected.minor;
            st.rejected[2]  = pol.rejected.slot;   st.rejected[3]  = pol.rejected.valid;
            st.n_drive = pol.n_drive; st.n_shadow = pol.n_shadow; st.n_drop = pol.n_drop;
            st.in_frames = in_frames; st.out_frames = out_frames; st.queue_drops = dq.drops + sq.drops + cq.drops;
            MsgReply(rcvid, EOK, &st, sizeof st);
            break;
        default:
            MsgError(rcvid, ENOSYS);
        }

        notify_verdictd();

        if (now_ms() - last_stat >= 5000) {
            last_stat = now_ms();
            LOG("firewall", "%s in=%u out=%u drive=%u shadow=%u quarantined=%u queued=%u drops=%u",
                mode_name(pol.mode), in_frames, out_frames, pol.n_drive, pol.n_shadow, pol.n_drop,
                r_count(&dq), dq.drops + sq.drops);
        }
    }
}
