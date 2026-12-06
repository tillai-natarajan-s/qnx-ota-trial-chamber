/* shadow - see technical report for role. Stub for Phase 0. */
#include <stdio.h>
#include "../common/proto.h"

int main(int argc, char *argv[])
{
    (void)argc; (void)argv;
#ifdef SIM
    printf("shadow: started (SIM build)\n");
#else
    printf("shadow: started\n");
#endif
    return 0;
}
