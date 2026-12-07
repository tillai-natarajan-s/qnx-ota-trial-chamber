/* step_dcmd.h - devctl commands for /dev/step0 (step_rm) */
#ifndef STEP_DCMD_H
#define STEP_DCMD_H
#include <devctl.h>
#include "proto.h"

#define STEP_PATH          "/dev/step0"
#define DCMD_STEP_SET      __DIOT(_DCMD_MISC, 0x51, step_cmd_t)     /* rate, dir, enable */
#define DCMD_STEP_SAFE     __DION(_DCMD_MISC, 0x52)                 /* ramp to hold speed */
#define DCMD_STEP_STATUS   __DIOF(_DCMD_MISC, 0x53, step_status_t)  /* read status */
#define DCMD_STEP_RSTSTATS __DION(_DCMD_MISC, 0x54)                 /* clear jitter stats */

#endif
