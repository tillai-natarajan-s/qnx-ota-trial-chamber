/*
 * verdictd - verdict daemon (report Section 9.7)
 *
 * Supervises one trial at a time:
 *   firewall pulse PULSE_FW_TRIAL  -> spawn the shadow chamber, start the clock
 *   shadow dies by a signal        -> REJECT (reason: signal name)
 *   shadow exits early             -> REJECT
 *   trial window ends, shadow alive, enough complete commands, contract ok
 *                                  -> ACCEPT
 *   otherwise                      -> REJECT (insufficient evidence)
 * Actions: tell the firewall (MT_FW_SETMODE), tell the sender (MT_GW_GUARD
 * ACCEPT / ROLLBACK -> STM32 0x7E0), append one JSON line to the verdict log.
 *
 * Contract: contractd (rules + ML anomaly model) judges the candidate's raw
 * traffic independently of the shadow. A hard rule violation rejects EARLY (does
 * not wait for the window); the ML result and the final contract result are used
 * at the end of the window. If contractd cannot be reached the candidate is
 * rejected (fail-safe) unless started with -C.
 *
 * options: -t trial_ms (8000)  -n min_cmds (3)  -s shadow_path (./shadow)
 *          -o verdict_log (verdicts.jsonl)  -C (no contract checker)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <sys/wait.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "proto.h"
#include "ipc.h"
#include "fwpolicy.h"
#include "util.h"

extern char **environ;

static int trial_ms = 8000, min_cmds = 3, use_contract = 1;
static const char *shadow_path = "./shadow";
static const char *log_path = "verdicts.jsonl";

static int self_coid = -1, fw_coid = -1, gw_coid = -1, cd_coid = -1, ev_coid = -1;
static int last_signal;
static uint64_t t_next_cq;
static char contract_note[160];

/* trial state */
static int      trial_active;
static ver_t    cand;
static pid_t    sh_pid;
static uint64_t t_start, t_deadline, t_normalize;
static msg_report_t last_rep;

static int connect_lazy(int *coid, const char *name)
{
    if (*coid == -1) *coid = name_open(name, 0);
    return *coid;
}

/* report a lifecycle event to evidence (best effort, never blocks the verdict) */
static void ev_send(int kind, int accept, const char *reason, const char *contract)
{
    if (connect_lazy(&ev_coid, NAME_EVIDENCE) == -1) return;
    msg_ev_t e;
    memset(&e, 0, sizeof e);
    e.type = MT_EV_EVENT; e.kind = (uint8_t)kind; e.accept = (uint8_t)accept;
    e.vmajor = cand.major; e.vminor = cand.minor; e.vslot = cand.slot;
    e.signal = (uint8_t)last_signal;
    e.frames = last_rep.frames; e.cmds_ok = last_rep.cmds_ok;
    e.trial_ms = trial_active || kind == EV_VERDICT ? (uint32_t)(now_ms() - t_start) : 0;
    if (reason)   snprintf(e.reason, sizeof e.reason, "%s", reason);
    if (contract) snprintf(e.contract, sizeof e.contract, "%s", contract);
    if (MsgSend(ev_coid, &e, sizeof e, NULL, 0) == -1) { name_close(ev_coid); ev_coid = -1; }
}

/* ask contractd; 0 on success */
static int contract_query(reply_contract_t *r)
{
    if (connect_lazy(&cd_coid, NAME_CONTRACT) == -1) return -1;
    msg_cd_t q = { MT_CD_VERDICT, 0 };
    if (MsgSend(cd_coid, &q, sizeof q, r, sizeof *r) == -1) { name_close(cd_coid); cd_coid = -1; return -1; }
    r->reason[sizeof r->reason - 1] = 0;
    return 0;
}

static void *waiter(void *arg)
{
    pid_t pid = (pid_t)(intptr_t)arg;
    int status = 0;
    if (waitpid(pid, &status, 0) == pid)
        MsgSendPulse(self_coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_VD_CHILD, status);
    return NULL;
}

static void start_shadow(void)
{
    char *args[] = { (char *)shadow_path, NULL };
    int rc = posix_spawn(&sh_pid, shadow_path, NULL, NULL, args, environ);
    if (rc != 0) { sh_pid = 0; LOG("verdictd", "cannot start %s: %s", shadow_path, strerror(rc)); return; }
    pthread_t th;
    pthread_create(&th, NULL, waiter, (void *)(intptr_t)sh_pid);
    pthread_detach(th);
}

static void set_fw_mode(fw_mode_t m, int verdict, ver_t v)
{
    if (connect_lazy(&fw_coid, NAME_FIREWALL) == -1) { LOG("verdictd", "firewall not reachable"); return; }
    msg_setmode_t s;
    memset(&s, 0, sizeof s);
    s.type = MT_FW_SETMODE; s.mode = m; s.verdict = (uint8_t)verdict;
    s.vmajor = v.major; s.vminor = v.minor; s.vslot = v.slot;
    if (MsgSend(fw_coid, &s, sizeof s, NULL, 0) == -1) { name_close(fw_coid); fw_coid = -1; }
}

static void guard_cmd(uint8_t cmd, ver_t v)
{
    if (connect_lazy(&gw_coid, NAME_GW) == -1) { LOG("verdictd", "uart_gw not reachable, STM32 not told"); return; }
    msg_guard_t g;
    memset(&g, 0, sizeof g);
    g.type = MT_GW_GUARD; g.cmd = cmd; g.vmajor = v.major; g.vminor = v.minor;
    if (MsgSend(gw_coid, &g, sizeof g, NULL, 0) == -1) { name_close(gw_coid); gw_coid = -1; }
}

static void log_verdict(const char *verdict, const char *reason)
{
    FILE *fp = fopen(log_path, "a");
    if (!fp) return;
    fprintf(fp, "{\"t_ms\":%llu,\"candidate\":\"%u.%u/%c\",\"verdict\":\"%s\",\"reason\":\"%s\","
                "\"trial_ms\":%llu,\"frames\":%u,\"cmds_ok\":%u,\"contract\":\"%s\"}\n",
            (unsigned long long)now_ms(), cand.major, cand.minor, cand.slot ? 'B' : 'A',
            verdict, reason, (unsigned long long)(now_ms() - t_start),
            last_rep.frames, last_rep.cmds_ok, contract_note);
    fclose(fp);
}

static void finish(int accept, const char *reason)
{
    if (!trial_active) return;
    trial_active = 0;
    if (sh_pid > 0) kill(sh_pid, SIGTERM);              /* no-op if it already died */
    LOG("verdictd", "VERDICT %s for v%u.%u/%c: %s  (frames=%u cmds_ok=%u after %llu ms)",
        accept ? "ACCEPT" : "REJECT", cand.major, cand.minor, cand.slot ? 'B' : 'A', reason,
        last_rep.frames, last_rep.cmds_ok, (unsigned long long)(now_ms() - t_start));
    LOG("verdictd", "contract: %s", contract_note[0] ? contract_note : "(not consulted)");
    log_verdict(accept ? "ACCEPT" : "REJECT", reason);
    ev_send(EV_VERDICT, accept, reason, contract_note);
    if (accept) {
        set_fw_mode(FW_ACTIVE_NEW, VERDICT_ACCEPT, cand);
        guard_cmd(GC_ACCEPT, cand);
        t_normalize = now_ms() + 1000;                  /* ACTIVE_NEW -> NORMAL after 1 s */
    } else {
        set_fw_mode(FW_NORMAL, VERDICT_REJECT, cand);
        guard_cmd(GC_ROLLBACK, cand);
    }
}

typedef union { struct _pulse pulse; uint16_t type; msg_report_t rep; } vd_msg_t;

int main(int argc, char *argv[])
{
    int c;
    while ((c = getopt(argc, argv, "t:n:s:o:C")) != -1) {
        switch (c) {
        case 't': trial_ms = atoi(optarg); break;
        case 'n': min_cmds = atoi(optarg); break;
        case 's': shadow_path = optarg; break;
        case 'o': log_path = optarg; break;
        case 'C': use_contract = 0; break;
        default: fprintf(stderr, "usage: verdictd [-t trial_ms] [-n min_cmds] [-s shadow] [-o log] [-C]\n"); return 1;
        }
    }
    pin_to_cpus(0xEu);
    if (set_sched(SCHED_FIFO, 40) == -1) perror("verdictd: sched");

    name_attach_t *att = name_attach(NULL, NAME_VERDICT, 0);
    if (!att) { perror("verdictd: name_attach"); return 1; }
    self_coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);

    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, self_coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_VD_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1) { perror("verdictd: timer"); return 1; }
    struct itimerspec its = { { 0, 100 * 1000000L }, { 0, 100 * 1000000L } };
    timer_settime(tid, 0, &its, NULL);

    LOG("verdictd", "up: trial window %d ms, need %d complete commands, contract checker %s, shadow=%s, log=%s",
        trial_ms, min_cmds, use_contract ? "ON" : "OFF", shadow_path, log_path);

    static vd_msg_t msg;
    for (;;) {
        int rcvid = MsgReceive(att->chid, &msg, sizeof msg, NULL);
        if (rcvid == -1) continue;

        if (rcvid == 0) {                               /* pulses */
            switch (msg.pulse.code) {
            case _PULSE_CODE_DISCONNECT: ConnectDetach(msg.pulse.scoid); break;

            case PULSE_FW_TRIAL:
                if (trial_active) break;
                cand = ver_make((uint8_t)VER_MAJOR(msg.pulse.value.sival_int),
                                (uint8_t)VER_MINOR(msg.pulse.value.sival_int),
                                (uint8_t)VER_SLOT(msg.pulse.value.sival_int));
                memset(&last_rep, 0, sizeof last_rep);
                contract_note[0] = 0;
                last_signal = 0;
                trial_active = 1;
                t_next_cq = now_ms() + 600;
                t_start = now_ms(); t_deadline = t_start + (uint64_t)trial_ms;
                LOG("verdictd", "TRIAL start for v%u.%u/%c, starting shadow chamber",
                    cand.major, cand.minor, cand.slot ? 'B' : 'A');
                ev_send(EV_TRIAL_START, 0, "candidate quarantined, shadow chamber started", NULL);
                start_shadow();
                if (sh_pid == 0) finish(0, "trial chamber could not be started (fail-safe reject)");
                break;

            case PULSE_VD_CHILD: {
                int st = msg.pulse.value.sival_int;
                if (!trial_active) break;               /* we ended it ourselves */
                char why[96];
                if (WIFSIGNALED(st)) last_signal = WTERMSIG(st);
                if (WIFSIGNALED(st))
                    snprintf(why, sizeof why, "shadow chamber killed by signal %d (%s) - candidate traffic faults the receiver",
                             WTERMSIG(st), WTERMSIG(st) == SIGSEGV ? "SIGSEGV" : strsignal(WTERMSIG(st)));
                else
                    snprintf(why, sizeof why, "shadow chamber exited early (status %d)", WEXITSTATUS(st));
                if (use_contract) {                       /* record the independent contract view too */
                    reply_contract_t r;
                    if (contract_query(&r) == 0) snprintf(contract_note, sizeof contract_note, "%s", r.reason);
                    else snprintf(contract_note, sizeof contract_note, "contract checker unreachable");
                }
                finish(0, why);
                break;
            }
            case PULSE_VD_TICK:
                if (trial_active && use_contract && now_ms() >= t_next_cq && now_ms() < t_deadline) {
                    t_next_cq = now_ms() + 500;                 /* early check: hard rule broken -> reject now */
                    reply_contract_t r;
                    if (contract_query(&r) == 0 && r.hard) {
                        snprintf(contract_note, sizeof contract_note, "%s", r.reason);
                        char why[160];
                        snprintf(why, sizeof why, "contract violation: %s", r.reason);
                        finish(0, why);
                    }
                }
                if (trial_active && now_ms() >= t_deadline) {
                    reply_contract_t r;
                    int have = use_contract ? contract_query(&r) : 0;
                    if (use_contract && have == 0) snprintf(contract_note, sizeof contract_note, "%s", r.reason);
                    if (last_rep.cmds_ok < (uint32_t)min_cmds) {
                        char why[96];
                        snprintf(why, sizeof why, "insufficient evidence: %u of %d complete commands", last_rep.cmds_ok, min_cmds);
                        finish(0, why);
                    } else if (use_contract && have != 0) {
                        finish(0, "contract checker unreachable (fail-safe reject)");
                    } else if (use_contract && !r.ok) {
                        char why[160];
                        snprintf(why, sizeof why, "contract violation: %s", r.reason);
                        finish(0, why);
                    } else finish(1, "chamber survived the window, all commands complete, contract ok");
                }
                if (t_normalize && now_ms() >= t_normalize) {
                    t_normalize = 0;
                    set_fw_mode(FW_NORMAL, VERDICT_NONE, cand);
                    ev_send(EV_ACTIVE_NORMAL, 1, "new version active, firewall back to NORMAL", NULL);
                }
                break;
            }
            continue;
        }

        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type == MT_SH_REPORT) {
            MsgReply(rcvid, EOK, NULL, 0);
            if (trial_active) { last_rep = msg.rep; ev_send(EV_SHADOW, 0, NULL, NULL); }
        } else MsgError(rcvid, ENOSYS);
    }
}
