/*
 * step_rm - stepper actuator resource manager (report Section 9.3)
 *
 * Registers /dev/step0. The ONLY path to the drive wheel.
 *   devctl DCMD_STEP_SET     {rate_sps, dir, enable}   (from drivectl, every 5 ms)
 *   devctl DCMD_STEP_SAFE    ramp to hold speed, coils energised
 *   devctl DCMD_STEP_STATUS  -> step_status_t
 *   cat /dev/step0           human-readable status
 *
 * Threads (both pinned to core 0):
 *   resource-manager thread  SCHED_FIFO 55 (inherits drivectl's 60 while serving it)
 *   step-generator thread    SCHED_FIFO 62, absolute-time sleeps, one wake per pulse
 *
 * Back-ends:
 *   SIM (x86_64 VM)  : pulses are counted and timestamped, no pins touched
 *   GPIO (Pi 5)      : STEP=GPIO17, DIR=GPIO27, EN=GPIO22 (active low)  [Pi bring-up]
 *
 * Watchdog: no DCMD_STEP_SET for 50 ms -> safe state (ramp to hold speed).
 *
 * options: -H hold_sps (400)  -A accel_sps_per_s (3200)  -c clock_period_ns (100000)  -q (quiet)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include "proto.h"
#include "step_dcmd.h"
#include "util.h"

#define WATCHDOG_NS   (50ull * 1000000ull)
#define MIN_SPS       40u           /* below this the wheel is treated as stopped */
#define MAX_SPS       2000u
#define HIST_US       2000          /* jitter histogram: 1 us bins up to 2 ms */

/* ------------------------------------------------------------ shared state */
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t target, hold, accel;
    double   current;               /* ramped rate, steps/s */
    uint8_t  dir, enable, safe;
    uint64_t last_set_ns, steps, last_pulse_ns;
    uint64_t jit_max;
    uint32_t hist[HIST_US + 1];
    uint64_t hist_n;
    uint32_t gaps;
} st;
static int quiet;

/* ------------------------------------------------------------ back-end */
#ifdef SIM
static int  hw_init(void)              { LOG("step_rm", "SIM back-end (no GPIO)"); return 0; }
static void hw_dir(int d)              { (void)d; }
static void hw_enable(int e)           { (void)e; }
static void hw_pulse(void)             { /* counted by caller */ }
#else
/* Pi 5 GPIO back-end - completed during Pi bring-up (Dec 12).
 * Plan: gpio-rp1 interface from the QNX Pi 5 BSP, or direct RP1 register
 * access via mmap_device_memory() if per-pulse latency is too high. */
static int  hw_init(void)              { LOG("step_rm", "GPIO back-end not implemented yet - build with SIM=1"); return -1; }
static void hw_dir(int d)              { (void)d; }
static void hw_enable(int e)           { (void)e; }
static void hw_pulse(void)             { }
#endif

/* ------------------------------------------------------------ statistics */
static void record_jitter(uint64_t j)
{
    if (j > st.jit_max) st.jit_max = j;
    uint64_t us = j / 1000u;
    st.hist[us > HIST_US ? HIST_US : us]++;
    st.hist_n++;
}
static uint64_t jitter_p99(void)
{
    if (!st.hist_n) return 0;
    uint64_t want = (st.hist_n * 99 + 99) / 100, acc = 0;
    for (int i = 0; i <= HIST_US; i++) { acc += st.hist[i]; if (acc >= want) return (uint64_t)i * 1000u; }
    return (uint64_t)HIST_US * 1000u;
}
static void fill_status(step_status_t *s)
{
    memset(s, 0, sizeof *s);
    s->rate_sps = (uint32_t)st.current;
    s->target_sps = st.target;
    s->dir = st.dir; s->enable = st.enable; s->safe = st.safe;
    s->step_count = st.steps;
    s->jitter_max_ns = st.jit_max;
    s->jitter_p99_ns = jitter_p99();
    s->last_set_age_ns = st.last_set_ns ? now_ns() - st.last_set_ns : 0;
    s->gaps_over_50ms = st.gaps;
}

/* ------------------------------------------------------------ step thread */
static void *step_thread(void *arg)
{
    (void)arg;
    if (set_sched(SCHED_FIFO, 62) == -1) perror("step_rm: step thread sched");

    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t next = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    uint64_t prev_period = 1000000;
    int running = 0;

    for (;;) {
        pthread_mutex_lock(&mtx);
        uint64_t t = now_ns();
        /* watchdog */
        if (!st.safe && st.last_set_ns && t - st.last_set_ns > WATCHDOG_NS) {
            st.safe = 1;
            st.target = st.hold;
            LOG("step_rm", "WATCHDOG: no command for >50 ms -> safe state (hold %u sps)", st.hold);
        }
        /* ramp current toward target, bounded acceleration */
        double dt = (double)prev_period / 1e9;
        double step = (double)st.accel * dt;
        double tgt = st.enable ? (double)st.target : 0.0;
        if (st.current < tgt) st.current = (st.current + step > tgt) ? tgt : st.current + step;
        else if (st.current > tgt) st.current = (st.current - step < tgt) ? tgt : st.current - step;
        if (st.current > 0 && st.current < MIN_SPS && tgt >= MIN_SPS) st.current = MIN_SPS;
        double rate = st.current;
        uint8_t dir = st.dir, en = st.enable;
        pthread_mutex_unlock(&mtx);

        hw_enable(en);
        hw_dir(dir);

        if (rate < MIN_SPS) {                     /* stopped: idle at 1 ms */
            running = 0;
            prev_period = 1000000;
            next = now_ns() + prev_period;
            ts.tv_sec = (time_t)(next / 1000000000ull); ts.tv_nsec = (long)(next % 1000000000ull);
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
            continue;
        }
        uint64_t period = (uint64_t)(1e9 / rate);
        if (!running) { next = now_ns(); running = 1; }
        next += period;
        prev_period = period;
        ts.tv_sec = (time_t)(next / 1000000000ull); ts.tv_nsec = (long)(next % 1000000000ull);
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);

        uint64_t woke = now_ns();
        hw_pulse();

        pthread_mutex_lock(&mtx);
        record_jitter(woke > next ? woke - next : next - woke);
        if (st.last_pulse_ns && woke - st.last_pulse_ns > WATCHDOG_NS) st.gaps++;
        st.last_pulse_ns = woke;
        st.steps++;
        pthread_mutex_unlock(&mtx);

        if (woke > next + 5 * period) next = woke;   /* fell far behind: re-anchor */
    }
    return NULL;
}

/* ------------------------------------------------------------ resource manager */
static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t      io_funcs;
static iofunc_attr_t          attr;

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;

    void *data = _DEVCTL_DATA(msg->i);
    int nbytes = 0;

    switch (msg->i.dcmd) {
    case DCMD_STEP_SET: {
        if (msg->i.nbytes < sizeof(step_cmd_t)) return EINVAL;
        step_cmd_t c; memcpy(&c, data, sizeof c);
        pthread_mutex_lock(&mtx);
        st.target = c.rate_sps > MAX_SPS ? MAX_SPS : c.rate_sps;
        st.dir = c.dir ? 1 : 0;
        st.enable = c.enable ? 1 : 0;
        if (st.safe) LOG("step_rm", "commands resumed -> leaving safe state");
        st.safe = 0;
        st.last_set_ns = now_ns();
        pthread_mutex_unlock(&mtx);
        break;
    }
    case DCMD_STEP_SAFE:
        pthread_mutex_lock(&mtx);
        st.safe = 1; st.target = st.hold;
        pthread_mutex_unlock(&mtx);
        break;
    case DCMD_STEP_STATUS: {
        step_status_t s;
        pthread_mutex_lock(&mtx); fill_status(&s); pthread_mutex_unlock(&mtx);
        memcpy(data, &s, sizeof s);
        nbytes = sizeof s;
        break;
    }
    case DCMD_STEP_RSTSTATS:
        pthread_mutex_lock(&mtx);
        st.jit_max = 0; memset(st.hist, 0, sizeof st.hist); st.hist_n = 0; st.gaps = 0;
        pthread_mutex_unlock(&mtx);
        break;
    default:
        return ENOSYS;
    }
    memset(&msg->o, 0, sizeof msg->o);
    msg->o.ret_val = 0;
    msg->o.nbytes = (uint32_t)nbytes;
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + (size_t)nbytes);
}

static int format_status(char *b, size_t n)
{
    step_status_t s;
    pthread_mutex_lock(&mtx); fill_status(&s); pthread_mutex_unlock(&mtx);
    return snprintf(b, n,
        "step_rm /dev/step0\n"
        "  rate        : %u sps (%.1f rpm)  target %u sps\n"
        "  dir/enable  : %s / %s\n"
        "  state       : %s\n"
        "  steps       : %llu\n"
        "  jitter      : max %llu us, p99 %llu us\n"
        "  gaps >50ms  : %u\n"
        "  last cmd    : %llu ms ago\n",
        s.rate_sps, s.rate_sps * 60.0 / STEPS_PER_REV, s.target_sps,
        s.dir ? "rev" : "fwd", s.enable ? "on" : "off",
        s.safe ? "SAFE (hold speed)" : "NORMAL",
        (unsigned long long)s.step_count,
        (unsigned long long)(s.jitter_max_ns / 1000u), (unsigned long long)(s.jitter_p99_ns / 1000u),
        s.gaps_over_50ms,
        (unsigned long long)(s.last_set_age_ns / 1000000u));
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    char buf[768];
    int len = format_status(buf, sizeof buf);
    off_t off = ocb->offset;
    int left = (off < len) ? (int)(len - off) : 0;
    int nb = left < (int)msg->i.nbytes ? left : (int)msg->i.nbytes;
    if (nb > 0) { MsgReply(ctp->rcvid, nb, buf + off, (size_t)nb); ocb->offset += nb; }
    else MsgReply(ctp->rcvid, 0, NULL, 0);
    return _RESMGR_NOREPLY;
}

static void *monitor_thread(void *arg)
{
    (void)arg;
    pin_to_cpus(0xEu);                      /* status printing stays off core 0 */
    set_sched(SCHED_OTHER, 10);
    for (;;) {
        sleep(1);
        if (quiet) continue;
        step_status_t s;
        pthread_mutex_lock(&mtx); fill_status(&s); pthread_mutex_unlock(&mtx);
        printf("[step_rm] %5.1f rpm  %4u sps  steps=%llu  jitter max=%llu us p99=%llu us  gaps=%u  %s\n",
               s.rate_sps * 60.0 / STEPS_PER_REV, s.rate_sps, (unsigned long long)s.step_count,
               (unsigned long long)(s.jitter_max_ns / 1000u), (unsigned long long)(s.jitter_p99_ns / 1000u),
               s.gaps_over_50ms, s.safe ? "SAFE" : "");
        fflush(stdout);
    }
    return NULL;
}

int main(int argc, char *argv[])
{
    st.hold = 400; st.accel = 3200; st.enable = 1;
    long clk_ns = 100000; int c;
    while ((c = getopt(argc, argv, "H:A:c:q")) != -1) {
        switch (c) {
        case 'H': st.hold = (uint32_t)atoi(optarg); break;
        case 'A': st.accel = (uint32_t)atoi(optarg); break;
        case 'c': clk_ns = atol(optarg); break;
        case 'q': quiet = 1; break;
        default: fprintf(stderr, "usage: step_rm [-H hold_sps] [-A accel] [-c clock_ns] [-q]\n"); return 1;
        }
    }

    if (pin_to_cpus(0x1u) == -1) perror("step_rm: pin core 0");
    if (set_sched(SCHED_FIFO, 55) == -1) perror("step_rm: sched");

    /* finer timer resolution so sub-millisecond pulse periods are honoured */
    struct _clockperiod cp = { (unsigned long)clk_ns, 0 };
    if (ClockPeriod(CLOCK_REALTIME, &cp, NULL, 0) == -1)
        LOG("step_rm", "ClockPeriod not available here (%s): running at default timer resolution", strerror(errno));

    if (hw_init() == -1) return 1;

    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }
    resmgr_attr_t rattr; memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.devctl = io_devctl;
    io_funcs.read = io_read;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);
    /* Day 4: replaced by secpol_resmgr_attach() so only drivectl_t may open it */
    if (resmgr_attach(dpp, &rattr, STEP_PATH, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach"); return 1;
    }

    pthread_t th;
    pthread_create(&th, NULL, step_thread, NULL);    /* inherits core-0 runmask */
    pthread_t mon;
    pthread_create(&mon, NULL, monitor_thread, NULL);

    LOG("step_rm", "%s ready (hold %u sps, accel %u sps/s)", STEP_PATH, st.hold, st.accel);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if ((ctp = dispatch_block(ctp)) == NULL) { perror("dispatch_block"); continue; }
        dispatch_handler(ctp);
    }
}
