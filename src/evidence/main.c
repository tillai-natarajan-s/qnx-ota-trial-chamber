/*
 * evidence - evidence recorder and OEM uplink (report Section 9.9)
 *
 * The ONLY guard process with network access. Everything else on the vehicle
 * talks QNX message passing only.
 *
 *  in : lifecycle events from verdictd / uart_gw   (MT_EV_EVENT, name "otg_ev")
 *       status polled every 250 ms: firewall (MT_FW_STATUS), wheel (/dev/step0
 *       DCMD_STEP_STATUS), contract checker (MT_CD_VERDICT)
 *  out: HTTP/JSON to the OEM server
 *       POST /api/v1/ingest/telemetry   live state (reply may carry a release command)
 *       POST /api/v1/ingest/event       lifecycle events
 *       POST /api/v1/ingest/evidence    one signed bundle per trial
 *                                       headers X-OTG-SHA256, X-OTG-HMAC (HMAC-SHA256, shared key)
 *  Bundles are also written to disk first (store-and-forward): if the server is
 *  down, nothing is lost; they are sent when the link returns.
 *  A release command from the server is passed to uart_gw (MT_GW_UPDATE).
 *
 * options: -s host:port (192.168.56.1:8000)  -i vehicle_id (QNX-VM-01)
 *          -k key_file (otg.key; demo key if missing)  -d dir (evidence)  -q
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sched.h>
#include <time.h>
#include <pthread.h>
#include <dirent.h>
#include <devctl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "proto.h"
#include "ipc.h"
#include "step_dcmd.h"
#include "sha256.h"
#include "util.h"
#include "record.h"

#define PERIOD_MS 250
#define EVQ 64

static char host[64] = "192.168.56.1";
static int  port = 8000;
static char vehicle[32] = "QNX-VM-01";
static char key[128] = "otg-demo-key-change-me";
static char dir[128] = "evidence";
static int  quiet;

/* ---------------------------------------------------------------- event queue */
static msg_ev_t evq[EVQ];
static uint64_t evq_t[EVQ];
static unsigned evh, evt;
static pthread_mutex_t evm = PTHREAD_MUTEX_INITIALIZER;

static void *rx_thread(void *arg)
{
    name_attach_t *att = arg;
    for (;;) {
        union { struct _pulse pulse; uint16_t type; msg_ev_t ev; } m;
        int rcvid = MsgReceive(att->chid, &m, sizeof m, NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) { if (m.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(m.pulse.scoid); continue; }
        if (m.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (m.type != MT_EV_EVENT) { MsgError(rcvid, ENOSYS); continue; }
        MsgReply(rcvid, EOK, NULL, 0);                 /* reply first: senders never wait on the network */
        pthread_mutex_lock(&evm);
        unsigned nx = (evh + 1) % EVQ;
        if (nx != evt) { evq[evh] = m.ev; evq_t[evh] = now_ms(); evh = nx; }
        pthread_mutex_unlock(&evm);
    }
    return NULL;
}
static int ev_pop(msg_ev_t *e, uint64_t *t)
{
    int ok = 0;
    pthread_mutex_lock(&evm);
    if (evt != evh) { *e = evq[evt]; *t = evq_t[evt]; evt = (evt + 1) % EVQ; ok = 1; }
    pthread_mutex_unlock(&evm);
    return ok;
}

/* ---------------------------------------------------------------- HTTP client */
static int link_up = 1;
static uint64_t next_try;

static int http_post(const char *path, const char *body, size_t blen, const char *xhdr, char *resp, size_t rlen)
{
    if (!link_up && now_ms() < next_try) return -1;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == -1) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) { close(s); return -1; }

    int fl = fcntl(s, F_GETFL, 0); fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int rc = connect(s, (struct sockaddr *)&a, sizeof a);
    if (rc == -1 && errno == EINPROGRESS) {
        fd_set w; FD_ZERO(&w); FD_SET(s, &w);
        struct timeval tv = { 0, 400000 };
        if (select(s + 1, NULL, &w, NULL, &tv) == 1) {
            int err = 0; socklen_t el = sizeof err;
            getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el);
            rc = err ? -1 : 0;
        } else rc = -1;
    }
    if (rc == -1) {
        close(s);
        if (link_up && !quiet) LOG("evidence", "OEM server %s:%d not reachable, storing locally and retrying", host, port);
        link_up = 0; next_try = now_ms() + 2000;
        return -1;
    }
    fcntl(s, F_SETFL, fl);
    struct timeval tv = { 1, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    char hdr[512];
    int hl = snprintf(hdr, sizeof hdr,
        "POST %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
        "X-OTG-Vehicle: %s\r\n%sConnection: close\r\n\r\n", path, host, port, blen, vehicle, xhdr ? xhdr : "");
    if (write(s, hdr, (size_t)hl) != hl || write(s, body, blen) != (ssize_t)blen) { close(s); return -1; }

    size_t got = 0; ssize_t n;
    while (got + 1 < rlen && (n = read(s, resp + got, rlen - 1 - got)) > 0) got += (size_t)n;
    resp[got] = 0;
    close(s);
    if (!link_up && !quiet) LOG("evidence", "OEM server link up");
    link_up = 1;
    int code = 0;
    sscanf(resp, "HTTP/1.%*d %d", &code);
    return code;
}

/* ---------------------------------------------------------------- bundles */
static char pending[32][192];
static int  npending;

static void bundle_store_and_queue(const char *json, int n)
{
    uint8_t h[32], m[32]; char hh[65], mh[65];
    sha256(json, (size_t)n, h);
    hmac_sha256(key, strlen(key), json, (size_t)n, m);
    hex32(h, hh); hex32(m, mh);

    char path[192], sig[200];
    snprintf(path, sizeof path, "%s/trial-%s-%s.json", dir, vehicle, hh + 56);
    FILE *f = fopen(path, "wb");
    if (!f) { LOG("evidence", "cannot write %s: %s", path, strerror(errno)); return; }
    fwrite(json, 1, (size_t)n, f); fclose(f);
    snprintf(sig, sizeof sig, "%s.sig", path);
    if ((f = fopen(sig, "w"))) { fprintf(f, "sha256 %s\nhmac-sha256 %s\n", hh, mh); fclose(f); }
    LOG("evidence", "bundle written %s (sha256 %.16s..., %d bytes)", path, hh, n);
    if (npending < 32) snprintf(pending[npending++], sizeof pending[0], "%s", path);
}

static void flush_pending(void)
{
    static char buf[32768], resp[1024];
    while (npending > 0 && link_up) {
        const char *path = pending[0];
        FILE *f = fopen(path, "rb");
        if (!f) goto drop;
        size_t n = fread(buf, 1, sizeof buf, f); fclose(f);
        uint8_t h[32], m[32]; char hh[65], mh[65], x[256];
        sha256(buf, n, h); hmac_sha256(key, strlen(key), buf, n, m); hex32(h, hh); hex32(m, mh);
        snprintf(x, sizeof x, "X-OTG-SHA256: %s\r\nX-OTG-HMAC: %s\r\n", hh, mh);
        int code = http_post("/api/v1/ingest/evidence", buf, n, x, resp, sizeof resp);
        if (code == -1) return;                       /* link down: keep it, retry later */
        if (code != 200 && code != 201 && code != 409)
            LOG("evidence", "server refused bundle %s (HTTP %d)", path, code);
        else {
            if (!quiet) LOG("evidence", "bundle delivered to OEM server (HTTP %d)", code);
            char sent[256]; snprintf(sent, sizeof sent, "%s.sent", path);
            FILE *sf = fopen(sent, "w"); if (sf) fclose(sf);
        }
    drop:
        memmove(pending[0], pending[1], sizeof pending[0] * (size_t)(npending - 1));
        npending--;
    }
}

/* ---------------------------------------------------------------- helpers */
static void ver_str(char *o, size_t n, const uint8_t v[4])
{
    if (v[3]) snprintf(o, n, "%u.%u/%c", v[0], v[1], v[2] ? 'B' : 'A');
    else o[0] = 0;
}
static const char *mode_name(uint32_t m) { return m == FW_TRIAL ? "TRIAL" : m == FW_ACTIVE_NEW ? "ACTIVE_NEW" : "NORMAL"; }
static const char *kind_name(int k)
{
    switch (k) {
    case EV_OTA_START: return "ota_start";      case EV_TRIAL_START: return "trial_start";
    case EV_SHADOW: return "shadow";            case EV_VERDICT: return "verdict";
    case EV_GUARD_SENT: return "guard_sent";    case EV_ROLLBACK: return "rollback";
    case EV_ACTIVE_NORMAL: return "active";     case EV_RELEASE_RX: return "release_rx";
    default: return "event";
    }
}
static void utc_now(char *o, size_t n)
{
    time_t t = time(NULL); struct tm tm; gmtime_r(&t, &tm);
    strftime(o, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

int main(int argc, char *argv[])
{
    int c;
    while ((c = getopt(argc, argv, "s:i:k:d:q")) != -1) {
        switch (c) {
        case 's': { char *p = strchr(optarg, ':'); if (p) { *p = 0; port = atoi(p + 1); } snprintf(host, sizeof host, "%s", optarg); break; }
        case 'i': snprintf(vehicle, sizeof vehicle, "%s", optarg); break;
        case 'k': {
            FILE *f = fopen(optarg, "r");
            if (f) {
                if (fgets(key, sizeof key, f)) key[strcspn(key, "\r\n")] = 0;
                fclose(f);
            } else {
                LOG("evidence", "key file %s not found, using demo key", optarg);
            }
            break;
        }
        case 'd': snprintf(dir, sizeof dir, "%s", optarg); break;
        case 'q': quiet = 1; break;
        default: fprintf(stderr, "usage: evidence [-s host:port] [-i vehicle] [-k keyfile] [-d dir] [-q]\n"); return 1;
        }
    }
    pin_to_cpus(0xEu);
    if (set_sched(SCHED_OTHER, 10) == -1) perror("evidence: sched");
    mkdir(dir, 0750);

    name_attach_t *att = name_attach(NULL, NAME_EVIDENCE, 0);
    if (!att) { perror("evidence: name_attach"); return 1; }
    pthread_t th; pthread_create(&th, NULL, rx_thread, att);

    /* re-queue bundles left on disk from earlier runs that never reached the server */
    DIR *d = opendir(dir);
    if (d) { struct dirent *de; while ((de = readdir(d)) && npending < 32) {
                 size_t l = strlen(de->d_name);
                 if (l > 5 && !strcmp(de->d_name + l - 5, ".json") && !strncmp(de->d_name, "trial-", 6)) {
                     char sent[256]; snprintf(sent, sizeof sent, "%s/%s.sent", dir, de->d_name);
                     if (access(sent, F_OK) != 0) snprintf(pending[npending++], sizeof pending[0], "%s/%s", dir, de->d_name);
                 } }
             closedir(d); }

    LOG("evidence", "up: vehicle %s, OEM server %s:%d, bundles in %s/ (%d queued from earlier)", vehicle, host, port, dir, npending);

    static rec_t rec; rec_init(&rec, vehicle);
    static char tel[4096], resp[2048], bundle[32768];
    int fw = -1, cd = -1, gw = -1, step = -1;
    struct timespec next; clock_gettime(CLOCK_MONOTONIC, &next);

    for (;;) {
        next.tv_nsec += PERIOD_MS * 1000000L;
        if (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        uint64_t t = now_ms();

        /* ---- poll the vehicle */
        reply_status_t fs; int have_fs = 0;
        if (fw == -1) fw = name_open(NAME_FIREWALL, 0);
        if (fw != -1) { msg_pull_t q = { MT_FW_STATUS, 0, 0 };
                        if (MsgSend(fw, &q, sizeof q, &fs, sizeof fs) == 0) have_fs = 1; else { name_close(fw); fw = -1; } }
        step_status_t ss; int have_ss = 0;
        if (step == -1) step = open(STEP_PATH, O_RDONLY);
        if (step != -1) { if (devctl(step, DCMD_STEP_STATUS, &ss, sizeof ss, NULL) == EOK) have_ss = 1; else { close(step); step = -1; } }
        reply_contract_t cr; int have_cr = 0;
        if (cd == -1) cd = name_open(NAME_CONTRACT, 0);
        if (cd != -1) { msg_cd_t q = { MT_CD_VERDICT, 0 };
                        if (MsgSend(cd, &q, sizeof q, &cr, sizeof cr) == 0) { have_cr = 1; cr.reason[sizeof cr.reason - 1] = 0; }
                        else { name_close(cd); cd = -1; } }

        char validated[16] = "", cand[16] = "", rejected[16] = "";
        if (have_fs) { ver_str(validated, sizeof validated, fs.validated); ver_str(cand, sizeof cand, fs.candidate);
                       ver_str(rejected, sizeof rejected, fs.rejected); }
        float rpm = have_ss ? (float)ss.rate_sps * 60.0f / (float)STEPS_PER_REV : 0.0f;
        unsigned age = have_ss ? (unsigned)(ss.last_set_age_ns / 1000000ull) : 9999;
        rec_sample(&rec, t, rpm, have_ss ? ss.safe : 0, age);

        /* ---- lifecycle events */
        msg_ev_t e; uint64_t et;
        while (ev_pop(&e, &et)) {
            char vs[16], text[200], esc[400], esc2[400];
            snprintf(vs, sizeof vs, "%u.%u/%c", e.vmajor, e.vminor, e.vslot ? 'B' : 'A');
            switch (e.kind) {
            case EV_TRIAL_START: {
                char utc[24]; utc_now(utc, sizeof utc);
                rec_start(&rec, et, (uint64_t)time(NULL), utc, vs, validated);
                snprintf(text, sizeof text, "candidate %s quarantined, shadow chamber started", vs); break; }
            case EV_SHADOW:
                snprintf(text, sizeof text, "shadow: %u frames, %u complete commands", e.frames, e.cmds_ok); break;
            case EV_VERDICT:
                snprintf(text, sizeof text, "%s: %s", e.accept ? "ACCEPT" : "REJECT", e.reason); break;
            case EV_GUARD_SENT:
                snprintf(text, sizeof text, "%s v%u sent to telematics module (%.120s)",
                         e.accept == GC_ACCEPT ? "ACCEPT" : "ROLLBACK", e.vmajor, e.reason); break;
            default:
                snprintf(text, sizeof text, "%s", e.reason); break;
            }
            if (e.kind != EV_SHADOW) rec_event(&rec, et, kind_name(e.kind), text);
            if (e.kind == EV_VERDICT)
                rec_verdict(&rec, et, e.accept, e.signal, e.frames, e.cmds_ok, e.trial_ms, e.reason, e.contract, 2500);

            json_esc(esc, sizeof esc, text); json_esc(esc2, sizeof esc2, e.contract);
            int n = snprintf(tel, sizeof tel,
                "{\"vehicle\":\"%s\",\"t_ms\":%llu,\"kind\":\"%s\",\"version\":\"%s\",\"accept\":%u,\"signal\":%u,"
                "\"frames\":%u,\"cmds_ok\":%u,\"trial_ms\":%u,\"text\":\"%s\",\"contract\":\"%s\"}",
                vehicle, (unsigned long long)et, kind_name(e.kind), vs, e.accept, e.signal,
                e.frames, e.cmds_ok, e.trial_ms, esc, esc2);
            http_post("/api/v1/ingest/event", tel, (size_t)n, NULL, resp, sizeof resp);
        }

        if (rec_due(&rec, t)) {
            int n = rec_build(&rec, bundle, sizeof bundle);
            if (n > 0) bundle_store_and_queue(bundle, n);
            else LOG("evidence", "bundle too large, dropped");
        }

        /* ---- live telemetry; the reply may carry an OEM release command */
        char cesc[300] = "";
        if (have_cr) json_esc(cesc, sizeof cesc, cr.reason);
        int n = snprintf(tel, sizeof tel,
            "{\"vehicle\":\"%s\",\"source\":\"qnx\",\"t_ms\":%llu,"
            "\"links\":{\"firewall\":%d,\"wheel\":%d,\"contract\":%d},"
            "\"fw\":{\"mode\":\"%s\",\"validated\":\"%s\",\"candidate\":\"%s\",\"rejected\":\"%s\","
            "\"in\":%u,\"to_drive\":%u,\"to_shadow\":%u,\"quarantined\":%u,\"queue_drops\":%u},"
            "\"wheel\":{\"rpm\":%.1f,\"target_rpm\":%.1f,\"safe\":%d,\"enable\":%d,\"steps\":%llu,"
            "\"jitter_max_us\":%llu,\"jitter_p99_us\":%llu,\"gaps\":%u,\"cmd_age_ms\":%u},"
            "\"contract\":{\"ok\":%u,\"hard\":%u,\"trained\":%u,\"base\":%u,\"windows\":%u,\"anom\":%u,"
            "\"worst_z\":%.1f,\"violations\":%u,\"reason\":\"%s\"},"
            "\"trial\":{\"active\":%d,\"candidate\":\"%s\",\"elapsed_ms\":%llu}}",
            vehicle, (unsigned long long)t, have_fs, have_ss, have_cr,
            have_fs ? mode_name(fs.mode) : "UNKNOWN", validated, cand, rejected,
            have_fs ? fs.in_frames : 0, have_fs ? fs.n_drive : 0, have_fs ? fs.n_shadow : 0,
            have_fs ? fs.n_drop : 0, have_fs ? fs.queue_drops : 0,
            rpm, have_ss ? (float)ss.target_sps * 60.0f / (float)STEPS_PER_REV : 0.0f,
            have_ss ? ss.safe : 0, have_ss ? ss.enable : 0, have_ss ? (unsigned long long)ss.step_count : 0ull,
            have_ss ? (unsigned long long)(ss.jitter_max_ns / 1000u) : 0ull,
            have_ss ? (unsigned long long)(ss.jitter_p99_ns / 1000u) : 0ull,
            have_ss ? ss.gaps_over_50ms : 0, age,
            have_cr ? cr.ok : 0, have_cr ? cr.hard : 0, have_cr ? cr.trained : 0, have_cr ? cr.base_windows : 0,
            have_cr ? cr.cand_windows : 0, have_cr ? cr.anom_windows : 0, have_cr ? cr.worst_z_x10 / 10.0 : 0.0,
            have_cr ? cr.n_viol : 0, cesc,
            rec.active, rec.active ? rec.candidate : "", rec.active ? (unsigned long long)(t - rec.t_start) : 0ull);
        int code = http_post("/api/v1/ingest/telemetry", tel, (size_t)n, NULL, resp, sizeof resp);
        if (code == 200) {
            char *b = strstr(resp, "\r\n\r\n");
            char *r = b ? strstr(b, "\"release\":") : NULL;
            int rel = r ? atoi(r + 10) : 0;
            if (rel > 0) {
                LOG("evidence", "OEM server released v%d.0 for this vehicle -> telematics gateway", rel);
                char txt[64]; snprintf(txt, sizeof txt, "OEM release of v%d.0 received from server", rel);
                rec_event(&rec, t, "release_rx", txt);
                if (gw == -1) gw = name_open(NAME_GW, 0);
                msg_update_t u; memset(&u, 0, sizeof u);
                u.type = MT_GW_UPDATE; u.vmajor = (uint8_t)rel;
                if (gw == -1 || MsgSend(gw, &u, sizeof u, NULL, 0) == -1) {
                    LOG("evidence", "telematics gateway not reachable, release not applied");
                    if (gw != -1) { name_close(gw); gw = -1; }
                }
            }
        }
        flush_pending();
    }
}
