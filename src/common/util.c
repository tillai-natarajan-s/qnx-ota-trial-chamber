#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include "util.h"

int pin_to_cpus(unsigned mask)
{
    int ncpu = _syspage_ptr->num_cpu;
    int nelem = RMSK_SIZE(ncpu);
    size_t sz = sizeof(int) + 2u * (size_t)nelem * sizeof(unsigned);
    int *rsizep = calloc(1, sz);
    if (!rsizep) return -1;
    unsigned *rmaskp   = (unsigned *)(rsizep + 1);
    unsigned *inheritp = rmaskp + nelem;
    *rsizep = nelem;
    for (int c = 0; c < ncpu && c < 32; c++)
        if (mask & (1u << c)) { RMSK_SET(c, rmaskp); RMSK_SET(c, inheritp); }
    int rc = ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT, rsizep);
    free(rsizep);
    return rc == -1 ? -1 : 0;
}

int set_sched(int policy, int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), policy, &sp);
    if (rc != 0) { errno = rc; return -1; }
    return 0;
}
