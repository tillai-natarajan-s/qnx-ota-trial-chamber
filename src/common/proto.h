/*
 * proto.h - shared protocol definitions (STM32 <-> Pi link and internal types)
 *
 * WIRE FORMAT (UART, 115200 8N1)
 *   A5 | ID_hi ID_lo | LEN | SEQ | MF | DATA[LEN] | CRC_hi CRC_lo | 5A
 *   - ID     : 16-bit, big-endian (high byte first)
 *   - LEN    : 0..8 payload bytes
 *   - SEQ    : per-ID counter, increments by 1 per frame (wraps 255 -> 0)
 *   - MF     : (frame_index << 4) | total_frames   ; single frame = 0x01
 *   - CRC    : CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflect, xorout 0)
 *              computed over ID_hi, ID_lo, LEN, SEQ, MF, DATA[0..LEN-1]
 *   - No byte stuffing. Receiver resynchronises on A5 and validates LEN, CRC, 5A.
 *   - Multi-byte payload fields are LITTLE-endian.
 */
#ifndef PROTO_H
#define PROTO_H
#include <stdint.h>

#define FRAME_SOF        0xA5
#define FRAME_EOF        0x5A
#define FRAME_MAX_DATA   8
#define FRAME_OVERHEAD   9            /* SOF+ID2+LEN+SEQ+MF+CRC2+EOF */
#define FRAME_MAX_WIRE   (FRAME_OVERHEAD + FRAME_MAX_DATA)
#define UART_BAUD        115200

/* ------------------------------------------------------------------ IDs */
#define ID_TBM_HEARTBEAT 0x100   /* STM32 -> Pi, every 100 ms              */
#define ID_REMOTE_CMD    0x1A2   /* STM32 -> Pi, 4 frames, every 2 s       */
#define ID_CONN_STATUS   0x1B0   /* STM32 -> Pi, every 200 ms              */
#define ID_UPDATE_STATUS 0x1F0   /* STM32 -> Pi, on change + every 1 s     */
#define ID_GUARD_CMD     0x7E0   /* Pi -> STM32, on decision               */

/* ------------------------------------------------- 0x100 TBM_HEARTBEAT
 * LEN = 8
 *  [0] ver_major  [1] ver_minor
 *  [2..5] uptime_ms (u32 LE)
 *  [6] health bits (bit0 = app ok, bit1 = link ok)
 *  [7] active slot (0 = A, 1 = B)
 */
#define HB_LEN 8

/* ------------------------------------------------- 0x1B0 CONN_STATUS
 * LEN = 6
 *  [0..1] gps_speed_kph_x10 (u16 LE)
 *  [2] link_quality 0..100
 *  [3] connected 0/1
 *  [4] board_temp_c (i8)
 *  [5] reserved 0
 */
#define CS_LEN 6

/* ------------------------------------------------- 0x1A2 REMOTE_CMD (4 frames x 8 bytes)
 * frame 0 (MF 0x04): [0..3] req_id (u32 LE)  [4] drive_mode (0 park,1 drive,2 eco)
 *                    [5] eco flag            [6..7] speed_limit_kph (u16 LE)
 * frame 1 (MF 0x14): [0..1] target_rpm (u16 LE, 0..120)  [2..3] accel_rpm_s (u16 LE)
 *                    [4] flags (bit0 reverse)            [5..7] reserved 0
 * frame 2 (MF 0x24): [0] profile_id (1..3, 0 = invalid)  [1] torque_pct (0..100)
 *                    [2..7] reserved 0
 * frame 3 (MF 0x34): [0..3] sender_time_ms (u32 LE)      [4..7] reserved 0
 *
 * v2 FAULT: intermittently omits frame 2 (MF 0x24). SEQ still increments
 * per transmitted frame, so the gap is only visible as a missing index.
 */
#define RC_FRAMES 4
#define RC_LEN    8

/* ------------------------------------------------- 0x1F0 UPDATE_STATUS
 * LEN = 4
 *  [0] state (UPD_IDLE / UPD_DOWNLOADED / UPD_PENDING / UPD_COMMITTED)
 *  [1] ver_major  [2] ver_minor  [3] slot (0 A / 1 B)
 */
#define US_LEN 4
enum { UPD_IDLE = 0, UPD_DOWNLOADED = 1, UPD_PENDING = 2, UPD_COMMITTED = 3 };

/* ------------------------------------------------- 0x7E0 GUARD_CMD (Pi -> STM32)
 * LEN = 3
 *  [0] cmd (GC_ACCEPT / GC_ROLLBACK / GC_ACK)  [1] ver_major  [2] ver_minor
 */
#define GC_LEN 3
enum { GC_ACCEPT = 1, GC_ROLLBACK = 2, GC_ACK = 3 };

/* ------------------------------------------------------------ in-memory frame */
typedef struct {
    uint16_t id;
    uint8_t  len;
    uint8_t  seq;
    uint8_t  mf;
    uint8_t  data[FRAME_MAX_DATA];
    uint64_t t_ns;               /* receive time, CLOCK_MONOTONIC ns (uart_gw) */
    uint8_t  phase;              /* set by firewall for contractd: 0 = validated traffic, 1 = candidate */
} frame_t;

#define MF_INDEX(mf)  (((mf) >> 4) & 0x0F)
#define MF_TOTAL(mf)  ((mf) & 0x0F)

/* firewall modes */
typedef enum { FW_NORMAL = 0, FW_TRIAL, FW_ACTIVE_NEW } fw_mode_t;

/* update lifecycle states (report Section 11) */
typedef enum { ST_IDLE = 0, ST_DOWNLOADED, ST_PENDING, ST_TRIAL,
               ST_REJECTED, ST_ROLLED_BACK, ST_ACCEPTED, ST_ACTIVE } upd_state_t;

/* ------------------------------------------------------------ step_rm interface */
typedef struct {
    uint32_t rate_sps;           /* steps per second, 0..2000 */
    uint8_t  dir;                /* 0 fwd, 1 rev */
    uint8_t  enable;             /* 1 = coils energised */
    uint8_t  pad[2];
} step_cmd_t;

typedef struct {
    uint32_t rate_sps;           /* current (ramped) rate */
    uint32_t target_sps;
    uint8_t  dir, enable, safe, pad;
    uint64_t step_count;
    uint64_t jitter_max_ns;
    uint64_t jitter_p99_ns;
    uint64_t last_set_age_ns;    /* time since last DCMD_STEP_SET */
    uint32_t gaps_over_50ms;     /* intervals > 50 ms with no pulse while target > 0 */
    uint32_t pad2;
} step_status_t;

#define STEPS_PER_REV   1600u    /* NEMA17 200 steps x 1/8 microstep */
#define RPM_TO_SPS(r)   ((uint32_t)((r) * STEPS_PER_REV / 60u))

#endif
