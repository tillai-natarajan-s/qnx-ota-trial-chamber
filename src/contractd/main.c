/*
 * contractd - contract checker daemon (report Section 9.8)
 *
 * Pulls an observer copy of ALL frames from the firewall (validated traffic
 * trains the baseline model, candidate traffic is checked) and answers verdictd's
 * MT_CD_VERDICT query. Works on raw frames, independently of librx and of the
 * shadow chamber: even a candidate that does not crash the receiver is judged.
 * The checking engine itself is in contract.c (host-tested).
 *
 * options: -b min_baseline_windows (5)   -v (log every status)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sched.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "proto.h"
#include "ipc.h"
#include "util.h"
#include "contract.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 5)

typedef union { struct _pulse pulse; uint16_t type; msg_cd_t q; } cd_msg_t;

int main(int argc, char *argv[])
{
    int min_base = 5, verbose = 0, c;
    while ((c = getopt(argc, argv, "b:v")) != -1) {
        if (c == 'b') min_base = atoi(optarg);
        else if (c == 'v') verbose = 1;
        else { fprintf(stderr, "usage: contractd [-b windows] [-v]\n"); return 1; }
    }
    pin_to_cpus(0xEu);
    if (set_sched(SCHED_FIFO, 30) == -1) perror("contractd: sched");

    name_attach_t *att = name_attach(NULL, NAME_CONTRACT, 0);
    if (!att) { perror("contractd: name_attach"); return 1; }

    int fw = -1;
    for (int i = 0; i < 50 && fw == -1; i++) { fw = name_open(NAME_FIREWALL, 0); if (fw == -1) usleep(100000); }
    if (fw == -1) { fprintf(stderr, "contractd: firewall not found\n"); return 1; }

    int self = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, self, SIGEV_PULSE_PRIO_INHERIT, PULSE_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1) { perror("contractd: timer"); return 1; }
    struct itimerspec its = { { 0, 20 * 1000000L }, { 0, 20 * 1000000L } };
    timer_settime(tid, 0, &its, NULL);

    static contract_t ct;
    ct_init(&ct, min_base);
    LOG("contractd", "up: baseline needs %d one-second windows of validated traffic", min_base);

    msg_pull_t pull = { MT_FW_CONTRACT, 0, BATCH_MAX };
    static reply_pull_t rep;
    static cd_msg_t msg;
    uint64_t last_stat = now_ms();
    uint32_t last_trained = 0;

    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;

        if (rcvid == 0) {
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) { ConnectDetach(msg.pulse.scoid); continue; }
            if (msg.pulse.code != PULSE_TICK) continue;
            for (int rounds = 0; rounds < 8; rounds++) {            /* drain bursts */
                if (MsgSend(fw, &pull, sizeof pull, &rep, sizeof rep) == -1) break;
                for (uint32_t i = 0; i < rep.n && i < BATCH_MAX; i++) ct_feed(&ct, &rep.f[i]);
                if (rep.n < BATCH_MAX) break;
            }
            if (!last_trained) {
                ct_result_t r; ct_result(&ct, &r);
                if (r.trained) { last_trained = 1; LOG("contractd", "ML baseline ready (%u windows of validated traffic)", r.base_windows); }
            }
            if (verbose && now_ms() - last_stat >= 5000) {
                last_stat = now_ms();
                ct_result_t r; ct_result(&ct, &r);
                LOG("contractd", "baseline=%u windows | candidate: windows=%u anomalous=%u violations=%u | %s",
                    r.base_windows, r.cand_windows, r.anom_windows, r.n_viol, r.reason);
            }
            continue;
        }

        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type == MT_CD_VERDICT) {
            ct_result_t r; ct_result(&ct, &r);
            reply_contract_t out;
            memset(&out, 0, sizeof out);
            out.ok = (uint32_t)r.ok; out.hard = (uint32_t)r.hard; out.n_viol = r.n_viol;
            out.cand_windows = r.cand_windows; out.anom_windows = r.anom_windows;
            out.base_windows = r.base_windows; out.trained = (uint32_t)r.trained;
            out.worst_z_x10 = (int32_t)(r.worst_z * 10.0);
            snprintf(out.reason, sizeof out.reason, "%s", r.reason);
            MsgReply(rcvid, EOK, &out, sizeof out);
        } else MsgError(rcvid, ENOSYS);
    }
}
