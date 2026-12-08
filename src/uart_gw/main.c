/*
 * uart_gw - serial gateway (report Section 9.4)
 *
 * Reads bytes from the telematics serial link, validates frames (SOF/EOF,
 * LEN, CRC-16), timestamps them and forwards them to the firewall by QNX
 * message passing. Never interprets payloads, so content cannot crash it.
 *
 *   uart_gw -d /dev/ser2            real STM32 on a serial port
 *   uart_gw -g 1|2|3                built-in software sender (v1 / v2 / v3)
 *   options: -b baud (115200)  -v (print every frame)
 *            -u V:T   (with -g) simulate an OTA update: switch the sender to
 *                     version V after T seconds
 *
 * Also receives the guard's decision from verdictd (MT_GW_GUARD) and passes it
 * to the telematics module as frame 0x7E0 (GUARD_CMD). With the software
 * sender, ROLLBACK reverts it to the previous version.
 */
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <termios.h>
#include <sched.h>
#include <pthread.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "proto.h"
#include "frame.h"
#include "ipc.h"
#include "util.h"
#include "tbmsim.h"

static int fw_coid = -1;
static int verbose = 0;
static msg_batch_t batch;
static uint32_t sent_frames, send_errors;
static int serial_fd = -1;                   /* real STM32 link (for GUARD_CMD), -1 in generator mode */
static volatile int rollback_req;
static volatile int release_req;             /* OEM release command (version major), 0 = none */
static int ev_coid = -1;

static void ev_send(int kind, int vmaj, int accept, const char *reason)
{
    if (ev_coid == -1) ev_coid = name_open(NAME_EVIDENCE, 0);
    if (ev_coid == -1) return;
    msg_ev_t e;
    memset(&e, 0, sizeof e);
    e.type = MT_EV_EVENT; e.kind = (uint8_t)kind; e.vmajor = (uint8_t)vmaj; e.accept = (uint8_t)accept;
    if (reason) snprintf(e.reason, sizeof e.reason, "%s", reason);
    if (MsgSend(ev_coid, &e, sizeof e, NULL, 0) == -1) { name_close(ev_coid); ev_coid = -1; }
}
static uint8_t guard_seq;

/* verdictd -> uart_gw: forward the decision to the telematics module */
static void *guard_thread(void *arg)
{
    name_attach_t *att = (name_attach_t *)arg;
    for (;;) {
        union { struct _pulse pulse; uint16_t type; msg_guard_t g; msg_update_t u; } m;
        int rcvid = MsgReceive(att->chid, &m, sizeof m, NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) { if (m.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(m.pulse.scoid); continue; }
        if (m.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (m.type == MT_GW_UPDATE) {
            MsgReply(rcvid, EOK, NULL, 0);
            if (serial_fd != -1) {
                LOG("uart_gw", "OEM release v%u.%u received; real module is updated by otaguard (not by uart_gw)", m.u.vmajor, m.u.vminor);
            } else {
                LOG("uart_gw", "OEM release v%u.%u received from server", m.u.vmajor, m.u.vminor);
                release_req = m.u.vmajor;
            }
            continue;
        }
        if (m.g.type != MT_GW_GUARD) { MsgError(rcvid, ENOSYS); continue; }

        LOG("uart_gw", "guard decision from verdictd: %s v%u.%u",
            m.g.cmd == GC_ACCEPT ? "ACCEPT" : "ROLLBACK", m.g.vmajor, m.g.vminor);
        if (m.g.cmd == GC_ROLLBACK) rollback_req = 1;
        if (serial_fd != -1) {
            frame_t f; memset(&f, 0, sizeof f);
            f.id = ID_GUARD_CMD; f.len = GC_LEN; f.seq = guard_seq++; f.mf = 0x01;
            f.data[0] = m.g.cmd; f.data[1] = m.g.vmajor; f.data[2] = m.g.vminor;
            uint8_t wire[FRAME_MAX_WIRE]; size_t w = frame_encode(&f, wire);
            if (write(serial_fd, wire, w) != (ssize_t)w) perror("uart_gw: write GUARD_CMD");
        }
        MsgReply(rcvid, EOK, NULL, 0);
        ev_send(EV_GUARD_SENT, m.g.vmajor, m.g.cmd,
                serial_fd != -1 ? "GUARD_CMD 0x7E0 sent to telematics module" : "guard decision applied to software sender");
    }
    return NULL;
}

static int fw_connect(void)
{
    for (int i = 0; i < 50 && fw_coid == -1; i++) {
        fw_coid = name_open(NAME_FIREWALL, 0);
        if (fw_coid == -1) usleep(100000);
    }
    return fw_coid == -1 ? -1 : 0;
}

static void flush_batch(void)
{
    if (batch.n == 0) return;
    batch.type = MT_FRAME_BATCH;
    size_t len = offsetof(msg_batch_t, f) + batch.n * sizeof(frame_t);
    if (MsgSend(fw_coid, &batch, len, NULL, 0) == -1) {
        send_errors++;
        if (errno == EBADF || errno == ESRCH) {          /* firewall restarted */
            name_close(fw_coid); fw_coid = -1; fw_connect();
        }
    } else sent_frames += batch.n;
    batch.n = 0;
}

static void push(const frame_t *f)
{
    if (verbose)
        printf("rx id=0x%03X len=%u seq=%3u mf=%02X  %02X %02X %02X %02X %02X %02X %02X %02X\n",
               f->id, f->len, f->seq, f->mf, f->data[0], f->data[1], f->data[2], f->data[3],
               f->data[4], f->data[5], f->data[6], f->data[7]);
    batch.f[batch.n++] = *f;
    if (batch.n == BATCH_MAX) flush_batch();
}

static int open_serial(const char *dev, speed_t baud)
{
    int fd = open(dev, O_RDWR | O_NOCTTY);
    if (fd == -1) { perror(dev); return -1; }
    struct termios t;
    if (tcgetattr(fd, &t) == -1) { perror("tcgetattr"); close(fd); return -1; }
    t.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
    t.c_oflag &= ~OPOST;
    t.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cflag &= ~(CSIZE | PARENB | CSTOPB);
    t.c_cflag |= CS8 | CREAD | CLOCAL;
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    cfsetispeed(&t, baud);
    cfsetospeed(&t, baud);
    if (tcsetattr(fd, TCSANOW, &t) == -1) { perror("tcsetattr"); close(fd); return -1; }
    tcflush(fd, TCIFLUSH);
    return fd;
}

static void run_serial(const char *dev, speed_t baud)
{
    int fd = open_serial(dev, baud);
    if (fd == -1) exit(1);
    serial_fd = fd;
    LOG("uart_gw", "reading %s at %lu baud", dev, (unsigned long)baud);
    frame_dec_t dec; frame_dec_init(&dec);
    uint8_t buf[256];
    uint64_t last_stat = now_ms();
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) { if (n == -1 && errno != EINTR) { perror("read"); usleep(10000); } continue; }
        uint64_t t = now_ns();
        frame_t f;
        for (ssize_t i = 0; i < n; i++)
            if (frame_dec_byte(&dec, buf[i], &f)) { f.t_ns = t; push(&f); }
        flush_batch();
        if (now_ms() - last_stat >= 5000) {
            last_stat = now_ms();
            LOG("uart_gw", "ok=%u crc_err=%u framing_err=%u resync=%u sent=%u send_err=%u",
                dec.ok, dec.crc_err, dec.framing_err, dec.resync_bytes, sent_frames, send_errors);
        }
    }
}

/* software sender: frames are encoded to wire bytes and decoded again,
 * so the full byte path (CRC, framing) is exercised exactly as with the STM32 */
static void run_generator(int version, int upd_ver, int upd_after_s)
{
    tbmsim_t sim; tbmsim_init(&sim, version, now_ms());
    int prev_ver = version;
    uint64_t t_start = now_ms();
    frame_dec_t dec; frame_dec_init(&dec);
    LOG("uart_gw", "software telematics sender v%d", version);
    struct timespec next; clock_gettime(CLOCK_MONOTONIC, &next);
    uint64_t last_stat = now_ms();
    for (;;) {
        if (release_req) {                                /* OEM pushed a version from the server */
            if (release_req != version) { upd_ver = release_req; upd_after_s = 0; t_start = now_ms(); }
            release_req = 0;
        }
        if (upd_ver && now_ms() - t_start >= (uint64_t)upd_after_s * 1000u) {
            LOG("uart_gw", "OTA UPDATE: telematics module switches v%d -> v%d", version, upd_ver);
            char r[64]; snprintf(r, sizeof r, "telematics module installed v%d.0 (was v%d.0)", upd_ver, version);
            ev_send(EV_OTA_START, upd_ver, 0, r);
            prev_ver = version; version = upd_ver; upd_ver = 0;
            tbmsim_init(&sim, version, now_ms());
        }
        if (rollback_req) {
            rollback_req = 0;
            LOG("uart_gw", "ROLLBACK: telematics module reverts v%d -> v%d", version, prev_ver);
            char r[64]; snprintf(r, sizeof r, "telematics module reverted to v%d.0", prev_ver);
            ev_send(EV_ROLLBACK, prev_ver, 0, r);
            version = prev_ver;
            tbmsim_init(&sim, version, now_ms());
        }
        frame_t out[16];
        int n = tbmsim_poll(&sim, now_ms(), out, 16);
        for (int i = 0; i < n; i++) {
            uint8_t wire[FRAME_MAX_WIRE]; size_t w = frame_encode(&out[i], wire);
            frame_t f;
            for (size_t k = 0; k < w; k++)
                if (frame_dec_byte(&dec, wire[k], &f)) { f.t_ns = now_ns(); push(&f); }
        }
        flush_batch();
        if (now_ms() - last_stat >= 5000) {
            last_stat = now_ms();
            LOG("uart_gw", "gen v%d ok=%u sent=%u send_err=%u", version, dec.ok, sent_frames, send_errors);
        }
        next.tv_nsec += 10 * 1000000L;                     /* 10 ms tick */
        if (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
}

int main(int argc, char *argv[])
{
    const char *dev = NULL; int gen = 0; long baud = UART_BAUD; int c;
    int upd_ver = 0, upd_after = 0;
    while ((c = getopt(argc, argv, "d:g:b:vu:")) != -1) {
        switch (c) {
        case 'd': dev = optarg; break;
        case 'g': gen = atoi(optarg); break;
        case 'b': baud = atol(optarg); break;
        case 'v': verbose = 1; break;
        case 'u': if (sscanf(optarg, "%d:%d", &upd_ver, &upd_after) != 2) { fprintf(stderr, "-u V:T\n"); return 1; } break;
        default:
            fprintf(stderr, "usage: uart_gw -d /dev/serN | -g 1|2|3  [-u V:T] [-b baud] [-v]\n");
            return 1;
        }
    }
    if (!dev && !gen) { fprintf(stderr, "uart_gw: give -d <device> or -g <version>\n"); return 1; }

    pin_to_cpus(0xEu);                     /* cores 1-3, never core 0 */
    if (set_sched(SCHED_FIFO, 50) == -1) perror("uart_gw: set_sched");

    if (fw_connect() == -1) { fprintf(stderr, "uart_gw: firewall '%s' not found\n", NAME_FIREWALL); return 1; }
    LOG("uart_gw", "connected to firewall");

    name_attach_t *gatt = name_attach(NULL, NAME_GW, 0);
    if (gatt) { pthread_t th; pthread_create(&th, NULL, guard_thread, gatt); pthread_detach(th); }
    else perror("uart_gw: name_attach (guard channel)");

    if (gen) run_generator(gen, upd_ver, upd_after);
    else     run_serial(dev, (speed_t)baud);
    return 0;
}
