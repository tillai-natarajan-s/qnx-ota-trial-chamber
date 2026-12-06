/* step_rm - see technical report for role. Stub for Phase 0. */
#include <stdio.h>
#include "../common/proto.h"

int main(int argc, char *argv[])
{
    (void)argc; (void)argv;
#ifdef SIM
    printf("step_rm: started (SIM build)\n");
#else
    printf("step_rm: started\n");
#endif
    return 0;
}
