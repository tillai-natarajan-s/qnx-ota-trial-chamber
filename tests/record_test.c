/* record_test.c - builds a signed evidence bundle on the host; tests/verify_bundle.py checks it */
#include <stdio.h>
#include <string.h>
#include "record.h"
#include "sha256.h"
int main(int argc, char **argv)
{
    const char *key = argc > 1 ? argv[1] : "otg-demo-key";
    static rec_t r; static char buf[32768];
    rec_init(&r, "QNX-VM-01");
    for (int t = 0; t < 3000; t += 250) rec_sample(&r, (uint64_t)t, 60.0f, 0, 3);
    rec_event(&r, 2900, "ota_start", "telematics module installed v2.0 (was v1.0) \"quoted\"");
    rec_start(&r, 3000, 1796730000ull, "2026-12-08T12:00:00Z", "2.0/B", "1.0/A");
    rec_event(&r, 3000, "trial_start", "candidate quarantined, shadow chamber started");
    for (int t = 3000; t < 7600; t += 250) rec_sample(&r, (uint64_t)t, 60.0f, 0, 4);
    rec_verdict(&r, 7548, 0, 11, 75, 2, 4548, "shadow chamber killed by signal 11 (SIGSEGV)", "R2 cmd#3 incomplete", 2000);
    rec_event(&r, 7550, "rollback", "telematics module reverted to v1.0");
    for (int t = 7600; t < 9600; t += 250) rec_sample(&r, (uint64_t)t, 60.0f, 0, 3);
    if (!rec_due(&r, 9548)) { printf("not due\n"); return 1; }
    int n = rec_build(&r, buf, sizeof buf);
    if (n < 0) { printf("overflow\n"); return 1; }
    uint8_t h[32], m[32]; char hh[65], mh[65];
    sha256(buf, (size_t)n, h); hmac_sha256(key, strlen(key), buf, (size_t)n, m); hex32(h, hh); hex32(m, mh);
    FILE *f = fopen("tests/bundle.json", "wb"); fwrite(buf, 1, (size_t)n, f); fclose(f);
    printf("%s %s %d\n", hh, mh, n);
    return 0;
}
