/*
 * host_test.c - runs on any PC with gcc (no QNX).
 * Pushes software-sender traffic through the wire codec into librx.
 *   host_test        -> v1 for 60 s simulated, then v3, then v2 in a child process
 * Expected: v1 and v3 apply every command; v2 kills the child with SIGSEGV
 * on the first command that is missing frame 2 (the latent librx defect).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include "frame.h"
#include "tbmsim.h"
#include "librx.h"

static int run(int version, int seconds, int print)
{
    tbmsim_t s; tbmsim_init(&s, version, 0);
    frame_dec_t d; frame_dec_init(&d);
    rx_state_t rx; rx_init(&rx);
    for (uint64_t ms = 0; ms < (uint64_t)seconds * 1000; ms += 10) {
        frame_t out[16];
        int n = tbmsim_poll(&s, ms, out, 16);
        for (int i = 0; i < n; i++) {
            uint8_t w[FRAME_MAX_WIRE]; size_t len = frame_encode(&out[i], w);
            frame_t f;
            for (size_t k = 0; k < len; k++)
                if (frame_dec_byte(&d, w[k], &f)) { f.t_ns = ms * 1000000ull; rx_feed(&rx, &f); }
        }
    }
    if (print)
        printf("v%d: frames=%u ok=%u crc_err=%u cmds_applied=%u target_rpm=%u profile=%s tbm=v%u.%u\n",
               version, rx.frames_in, d.ok, d.crc_err, rx.cmds_applied, rx.target_rpm,
               rx.profile ? rx.profile->name : "-", rx.tbm_ver_major, rx.tbm_ver_minor);
    return (int)rx.cmds_applied;
}

int main(void)
{
    int fails = 0;
    /* CRC known-answer test: CRC-16/CCITT-FALSE("123456789") = 0x29B1 */
    uint16_t kat = crc16_ccitt((const uint8_t *)"123456789", 9);
    printf("crc16 KAT: 0x%04X %s\n", kat, kat == 0x29B1 ? "OK" : "FAIL"); fails += kat != 0x29B1;

    int a1 = run(1, 60, 1); fails += a1 != 30;
    int a3 = run(3, 60, 1); fails += a3 != 30;

    pid_t pid = fork();
    if (pid == 0) { run(2, 60, 1); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("v2: receiver process killed by signal %d (%s) - latent defect reproduced\n",
                                WTERMSIG(st), strsignal(WTERMSIG(st)));
    else { printf("v2: receiver survived - defect NOT reproduced\n"); fails++; }

    printf("%s\n", fails ? "HOST TEST FAILED" : "HOST TEST PASSED");
    return fails ? 1 : 0;
}
