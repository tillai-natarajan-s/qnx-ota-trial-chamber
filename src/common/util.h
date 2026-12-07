/* util.h - small helpers shared by guard processes (QNX) */
#ifndef UTIL_H
#define UTIL_H
#include <stdint.h>
#include <time.h>

static inline uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static inline uint64_t now_ms(void) { return now_ns() / 1000000ull; }

/* Pin calling thread (and threads it creates) to the CPUs in mask. 0 on success. */
int  pin_to_cpus(unsigned mask);
/* Set calling thread's policy and priority. 0 on success. */
int  set_sched(int policy, int prio);

#define LOG(tag, ...) do { fprintf(stderr, "[%s] ", tag); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)

#endif
