/*
 * firewall - frame firewall (report Section 9.5)
 *
 * Day-1 version: NORMAL mode only = validated pass-through queue.
 *   uart_gw  --MT_FRAME_BATCH-->  firewall  <--MT_FW_PULL--  drivectl
 * TRIAL / ACTIVE_NEW, contract checks, shadow feed and safe defaults are
 * added on Day 2-3. In a MONOLITHIC build this stays a plain pass-through
 * forever, which is exactly "today's vehicle": no guard between sender and
 * the safety-critical receiver.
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
#include "util.h"

#define QLEN 1024                      /* frames; ~3 s of traffic */

static frame_t q[QLEN];
static unsigned qhead, qtail, qdrops;
static fw_mode_t mode = FW_NORMAL;
static uint32_t in_frames, out_frames;

static void q_put(const frame_t *f)
{
    unsigned nx = (qhead + 1) % QLEN;
    if (nx == qtail) { qtail = (qtail + 1) % QLEN; qdrops++; }   /* drop oldest */
    q[qhead] = *f; qhead = nx;
}
static int q_get(frame_t *f)
{
    if (qtail == qhead) return 0;
    *f = q[qtail]; qtail = (qtail + 1) % QLEN;
    return 1;
}

typedef union {
    struct _pulse pulse;
    uint16_t      type;
    msg_batch_t   batch;
    msg_pull_t    pull;
    msg_setmode_t setmode;
} fw_msg_t;

int main(void)
{
    pin_to_cpus(0xEu);                                  /* cores 1-3 */
    if (set_sched(SCHED_FIFO, 50) == -1) perror("firewall: set_sched");

    name_attach_t *att = name_attach(NULL, NAME_FIREWALL, 0);
    if (!att) { perror("firewall: name_attach"); return 1; }
#ifdef MONOLITHIC
    LOG("firewall", "MONOLITHIC build: pass-through only, no guard");
#else
    LOG("firewall", "up, mode NORMAL (pass-through, Day-1)");
#endif

    static fw_msg_t msg;
    static reply_pull_t rep;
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
            for (uint32_t i = 0; i < n; i++) q_put(&msg.batch.f[i]);
            in_frames += n;
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        }
        case MT_FW_PULL: {
            uint32_t max = msg.pull.max ? msg.pull.max : BATCH_MAX;
            if (max > BATCH_MAX) max = BATCH_MAX;
            rep.n = 0; rep.mode = mode; rep.safe_defaults = 0;
            while (rep.n < max && q_get(&rep.f[rep.n])) rep.n++;
            out_frames += rep.n;
            MsgReply(rcvid, EOK, &rep, offsetof(reply_pull_t, f) + rep.n * sizeof(frame_t));
            break;
        }
        case MT_FW_SETMODE:
            mode = (fw_mode_t)msg.setmode.mode;
            LOG("firewall", "mode -> %d", mode);
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        default:
            MsgError(rcvid, ENOSYS);
        }

        if (now_ms() - last_stat >= 5000) {
            last_stat = now_ms();
            LOG("firewall", "in=%u out=%u queued=%u drops=%u", in_frames, out_frames,
                (qhead + QLEN - qtail) % QLEN, qdrops);
        }
    }
}
