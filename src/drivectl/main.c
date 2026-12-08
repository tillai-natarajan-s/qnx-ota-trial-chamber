/*
 * drivectl - the drive controller (report Section 9.2)
 * Stands for the vehicle's hybrid control processor.
 *
 *  - core 0 only (runmask + inherit mask), SCHED_FIFO 60
 *  - 5 ms periodic loop driven by a QNX timer pulse
 *  - pulls frames from the firewall (never raw sender traffic in guarded mode)
 *  - librx turns frames into receiver state
 *  - commands the wheel through /dev/step0 (devctl), never touches pins
 *
 * In a MONOLITHIC build the firewall is a plain pass-through, so new-version
 * traffic reaches librx here directly: with telematics v2 this process dies,
 * which is the failure the project prevents.
 *
 * options: -p period_ms (5)  -q (quiet)
 */
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sched.h>
#include <time.h>
#include <devctl.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/siginfo.h>
#include "proto.h"
#include "ipc.h"
#include "step_dcmd.h"
#include "librx.h"
#include "util.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 1)

static int fw_coid = -1, step_fd = -1, quiet;

static int connect_all(void)
{
    for (int i = 0; i < 50 && (fw_coid == -1 || step_fd == -1); i++) {
        if (fw_coid == -1) fw_coid = name_open(NAME_FIREWALL, 0);
        if (step_fd == -1) step_fd = open(STEP_PATH, O_RDWR);
        if (fw_coid == -1 || step_fd == -1) usleep(100000);
    }
    if (fw_coid == -1) { fprintf(stderr, "drivectl: firewall not found\n"); return -1; }
    if (step_fd == -1) { perror("drivectl: " STEP_PATH); return -1; }
    return 0;
}

int main(int argc, char *argv[])
{
    int period_ms = 5, c;
    while ((c = getopt(argc, argv, "p:q")) != -1) {
        if (c == 'p') period_ms = atoi(optarg);
        else if (c == 'q') quiet = 1;
        else { fprintf(stderr, "usage: drivectl [-p period_ms] [-q]\n"); return 1; }
    }

    if (pin_to_cpus(0x1u) == -1) perror("drivectl: pin core 0");
    if (set_sched(SCHED_FIFO, 60) == -1) perror("drivectl: sched");
    if (connect_all() == -1) return 1;

    int chid = ChannelCreate(_NTO_CHF_PRIVATE);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1) { perror("timer_create"); return 1; }
    struct itimerspec its;
    its.it_value.tv_sec = 0;    its.it_value.tv_nsec = (long)period_ms * 1000000L;
    its.it_interval = its.it_value;
    timer_settime(tid, 0, &its, NULL);

    rx_state_t rx; rx_init(&rx);
    msg_pull_t pull = { MT_FW_PULL, 0, BATCH_MAX };
    static reply_pull_t rep;

    uint64_t period_ns = (uint64_t)period_ms * 1000000ull;
    uint64_t expected = now_ns() + period_ns;
    uint64_t lat_max = 0, loops = 0, last_stat = now_ms();
    uint32_t pull_err = 0, safe_flag = 0, mode_now = 0;

#ifdef MONOLITHIC
    LOG("drivectl", "up (MONOLITHIC baseline), core 0, FIFO 60, %d ms loop", period_ms);
#else
    LOG("drivectl", "up, core 0, FIFO 60, %d ms loop", period_ms);
#endif

    for (;;) {
        struct _pulse p;
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) continue;
        if (p.code != PULSE_TICK) continue;

        uint64_t t = now_ns();
        uint64_t lat = t > expected ? t - expected : 0;
        if (lat > lat_max) lat_max = lat;
        expected += period_ns;
        if (t > expected + 10 * period_ns) expected = t + period_ns;   /* re-anchor after a stall */
        loops++;

        /* 1. inputs: clean frames (or, later, safe defaults) from the firewall */
        if (MsgSend(fw_coid, &pull, sizeof pull, &rep, sizeof rep) == -1) {
            pull_err++;
            rep.n = 0;
        }
        safe_flag = rep.safe_defaults; mode_now = rep.mode;
        /* safe_defaults: the firewall holds a candidate in trial; rx keeps its last
         * validated command, so the wheel keeps doing exactly what it was doing */
        for (uint32_t i = 0; i < rep.n && i < BATCH_MAX; i++)
            rx_feed(&rx, &rep.f[i]);                     /* librx: the code under suspicion */

        /* 2. control law: wheel speed from the last complete remote command */
        step_cmd_t cmd; memset(&cmd, 0, sizeof cmd);
        cmd.enable = 1;
        if (rx.cmd_valid && rx.drive_mode != 0) {
            cmd.rate_sps = RPM_TO_SPS(rx.target_rpm);
            cmd.dir = rx.reverse;
        }

        /* 3. output: only via /dev/step0 */
        devctl(step_fd, DCMD_STEP_SET, &cmd, sizeof cmd, NULL);

        /* 4. once a second: status */
        if (!quiet && now_ms() - last_stat >= 1000) {
            last_stat = now_ms();
            printf("[drivectl] loops=%llu lat_max=%llu us | TBM v%u.%u slot %c | cmds=%u target=%u rpm profile=%s | fw=%s%s | pull_err=%u\n",
                   (unsigned long long)loops, (unsigned long long)(lat_max / 1000u),
                   rx.tbm_ver_major, rx.tbm_ver_minor, rx.tbm_slot ? 'B' : 'A',
                   rx.cmds_applied, rx.target_rpm, rx.profile ? rx.profile->name : "-",
                   mode_now == FW_TRIAL ? "TRIAL" : mode_now == FW_ACTIVE_NEW ? "ACTIVE_NEW" : "NORMAL",
                   safe_flag ? " HOLD-LAST-VALIDATED" : "", pull_err);
            fflush(stdout);
            lat_max = 0;
        }
    }
}
