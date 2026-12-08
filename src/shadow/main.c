/*
 * shadow - the trial chamber (report Section 9.6)
 *
 * Runs the SAME receiver library (librx) as drivectl, fed with the candidate
 * firmware's frames, in its own process: own address space, lowest real-time
 * priority, never on core 0. If the candidate's traffic triggers the latent
 * librx defect, THIS process dies - not drivectl - and verdictd reads the exit
 * signal from the process table. QNX process isolation is the mechanism.
 *
 * Started and supervised by verdictd for the duration of one trial.
 * Pulls frames with MT_FW_SHADOW, reports progress to verdictd every 500 ms,
 * and exits by itself when the firewall leaves TRIAL.
 *
 * options: -q (quiet)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "proto.h"
#include "ipc.h"
#include "librx.h"
#include "util.h"

static int connect_name(const char *name)
{
    int c = -1;
    for (int i = 0; i < 50 && c == -1; i++) {
        c = name_open(name, 0);
        if (c == -1) usleep(100000);
    }
    return c;
}

int main(int argc, char *argv[])
{
    int quiet = 0, c;
    while ((c = getopt(argc, argv, "q")) != -1) if (c == 'q') quiet = 1;

    pin_to_cpus(0xEu);                                   /* cores 1-3 only */
    if (set_sched(SCHED_FIFO, 20) == -1) perror("shadow: sched");   /* far below drivectl (60) */

    int fw = connect_name(NAME_FIREWALL);
    int vd = connect_name(NAME_VERDICT);
    if (fw == -1) { fprintf(stderr, "shadow: firewall not found\n"); return 1; }
    if (vd == -1) { fprintf(stderr, "shadow: verdictd not found\n"); return 1; }
    if (!quiet) LOG("shadow", "chamber up (pid %d), feeding candidate traffic to librx", (int)getpid());

    rx_state_t rx; rx_init(&rx);
    msg_pull_t pull = { MT_FW_SHADOW, 0, BATCH_MAX };
    static reply_pull_t rep;
    uint64_t last_rep = 0;

    for (;;) {
        if (MsgSend(fw, &pull, sizeof pull, &rep, sizeof rep) == -1) { usleep(20000); continue; }
        if (rep.mode != FW_TRIAL) {                      /* trial over */
            if (!quiet) LOG("shadow", "firewall left TRIAL, chamber closing");
            return 0;
        }
        for (uint32_t i = 0; i < rep.n && i < BATCH_MAX; i++)
            rx_feed(&rx, &rep.f[i]);                     /* a faulty candidate kills us HERE */

        if (now_ms() - last_rep >= 500) {
            last_rep = now_ms();
            msg_report_t r;
            memset(&r, 0, sizeof r);
            r.type = MT_SH_REPORT;
            r.frames = rx.frames_in;
            r.cmds_ok = rx.cmds_applied;
            r.last_req_id = rx.req_id;
            r.vmajor = rx.tbm_ver_major; r.vminor = rx.tbm_ver_minor; r.vslot = rx.tbm_slot;
            MsgSend(vd, &r, sizeof r, NULL, 0);
        }
        usleep(5000);
    }
}
