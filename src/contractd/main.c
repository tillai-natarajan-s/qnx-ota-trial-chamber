/* contractd - see technical report for role. Stub for Phase 0. */
#include <stdio.h>
#include "../common/proto.h"

int main(int argc, char *argv[])
{
    (void)argc; (void)argv;
#ifdef SIM
    printf("contractd: started (SIM build)\n");
#else
    printf("contractd: started\n");
#endif
    return 0;
}
