/* proto.h - shared definitions: frame format, IDs, internal message types */
#ifndef PROTO_H
#define PROTO_H
#include <stdint.h>

#define FRAME_SOF        0xA5
#define FRAME_EOF        0x5A
#define FRAME_MAX_DATA   8
#define UART_BAUD        115200

/* CAN-style identifiers (report Section 10.1) */
#define ID_TBM_HEARTBEAT 0x100   /* STM32 -> Pi, 100 ms  */
#define ID_REMOTE_CMD    0x1A2   /* STM32 -> Pi, multi-frame (4) */
#define ID_CONN_STATUS   0x1B0   /* STM32 -> Pi, 200 ms  */
#define ID_UPDATE_STATUS 0x1F0   /* STM32 -> Pi, on change */
#define ID_GUARD_CMD     0x7E0   /* Pi -> STM32, ACCEPT/ROLLBACK */

typedef struct {
    uint16_t id;
    uint8_t  len;
    uint8_t  seq;
    uint8_t  mf;                 /* multi-frame: index<<4 | total */
    uint8_t  data[FRAME_MAX_DATA];
    uint64_t t_ns;               /* receive timestamp (uart_gw) */
} frame_t;

/* firewall modes */
typedef enum { FW_NORMAL = 0, FW_TRIAL, FW_ACTIVE_NEW } fw_mode_t;

/* update lifecycle states (report Section 11) */
typedef enum { ST_IDLE = 0, ST_DOWNLOADED, ST_PENDING, ST_TRIAL,
               ST_REJECTED, ST_ROLLED_BACK, ST_ACCEPTED, ST_ACTIVE } upd_state_t;

/* step_rm command (report Section 9.3) */
typedef struct {
    uint32_t rate_sps;           /* steps per second, 0..2000 */
    uint8_t  dir;                /* 0 fwd, 1 rev */
    uint8_t  enable;             /* 1 = coils energised */
} step_cmd_t;

#endif
