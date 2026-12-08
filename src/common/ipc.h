/* ipc.h - QNX message-passing interface between guard processes */
#ifndef IPC_H
#define IPC_H
#include <stdint.h>
#include <sys/iomsg.h>
#include <sys/siginfo.h>
#include "proto.h"

/* names registered with name_attach() -> /dev/name/local/<name> */
#define NAME_FIREWALL  "otg_fw"
#define NAME_VERDICT   "otg_vd"
#define NAME_GW        "otg_gw"
#define NAME_CONTRACT  "otg_cd"
#define NAME_EVIDENCE  "otg_ev"

/* message types: must be > _IO_MAX so they never clash with I/O messages */
#define MT_FRAME_BATCH  (_IO_MAX + 0x100)   /* uart_gw  -> firewall   */
#define MT_FW_PULL      (_IO_MAX + 0x101)   /* drivectl -> firewall   */
#define MT_FW_SETMODE   (_IO_MAX + 0x102)   /* verdictd -> firewall   */
#define MT_FW_SHADOW    (_IO_MAX + 0x103)   /* shadow   -> firewall: pull trial frames */
#define MT_FW_STATUS    (_IO_MAX + 0x104)   /* anyone   -> firewall: read status       */
#define MT_FW_CONTRACT  (_IO_MAX + 0x105)   /* contractd -> firewall: pull observer copy */
#define MT_CD_VERDICT   (_IO_MAX + 0x130)   /* verdictd -> contractd: contract result    */
#define MT_SH_REPORT    (_IO_MAX + 0x110)   /* shadow   -> verdictd: trial progress    */
#define MT_GW_GUARD     (_IO_MAX + 0x120)   /* verdictd -> uart_gw: ACCEPT/ROLLBACK    */
#define MT_GW_UPDATE    (_IO_MAX + 0x121)   /* evidence -> uart_gw: release a version (OEM command) */
#define MT_EV_EVENT     (_IO_MAX + 0x140)   /* verdictd/uart_gw -> evidence: lifecycle event */

/* pulses */
#define PULSE_FW_TRIAL  (_PULSE_CODE_MINAVAIL + 2)  /* firewall -> verdictd, value = packed version */
#define PULSE_VD_TICK   (_PULSE_CODE_MINAVAIL + 3)  /* verdictd timer */
#define PULSE_VD_CHILD  (_PULSE_CODE_MINAVAIL + 4)  /* verdictd waiter thread: shadow exited, value = wait status */

#define VER_PACK(ma, mi, sl)  ((int)(((ma) << 16) | ((mi) << 8) | (sl)))
#define VER_MAJOR(v)  (((v) >> 16) & 0xFF)
#define VER_MINOR(v)  (((v) >> 8) & 0xFF)
#define VER_SLOT(v)   ((v) & 0xFF)

#define BATCH_MAX 32

typedef struct {
    uint16_t type;
    uint16_t subtype;
    uint32_t n;
    frame_t  f[BATCH_MAX];
} msg_batch_t;                 /* used for MT_FRAME_BATCH and the reply to MT_FW_PULL */

typedef struct {
    uint16_t type;
    uint16_t subtype;
    uint32_t max;
} msg_pull_t;

typedef struct {
    uint16_t type;
    uint16_t subtype;
    uint32_t mode;             /* fw_mode_t */
    uint8_t  verdict;          /* VERDICT_NONE / ACCEPT / REJECT (fwpolicy.h) */
    uint8_t  vmajor, vminor, vslot;   /* the version the verdict is about */
} msg_setmode_t;

typedef struct {               /* verdictd -> uart_gw */
    uint16_t type;
    uint16_t subtype;
    uint8_t  cmd;              /* GC_ACCEPT / GC_ROLLBACK (proto.h) */
    uint8_t  vmajor, vminor, pad;
} msg_guard_t;

typedef struct {               /* evidence -> uart_gw */
    uint16_t type;
    uint16_t subtype;
    uint8_t  vmajor, vminor, pad[2];
} msg_update_t;

/* lifecycle events -> evidence (store-and-forward to the OEM server) */
enum { EV_OTA_START = 1, EV_TRIAL_START, EV_SHADOW, EV_VERDICT, EV_GUARD_SENT, EV_ROLLBACK,
       EV_ACTIVE_NORMAL, EV_RELEASE_RX };
typedef struct {
    uint16_t type;             /* MT_EV_EVENT */
    uint16_t subtype;
    uint8_t  kind;             /* EV_* */
    uint8_t  vmajor, vminor, vslot;
    uint8_t  accept;           /* EV_VERDICT: 1 accept, 0 reject; EV_GUARD_SENT: GC_* */
    uint8_t  signal;           /* EV_VERDICT: signal that killed the shadow, 0 if none */
    uint8_t  pad[2];
    uint32_t frames, cmds_ok, trial_ms;
    char     reason[160];
    char     contract[160];
} msg_ev_t;

typedef struct {               /* shadow -> verdictd */
    uint16_t type;
    uint16_t subtype;
    uint32_t frames;           /* frames the chamber has processed */
    uint32_t cmds_ok;          /* complete remote commands applied without fault */
    uint32_t last_req_id;
    uint8_t  vmajor, vminor, vslot, pad;
} msg_report_t;

typedef struct {               /* verdictd -> contractd */
    uint16_t type;
    uint16_t subtype;
} msg_cd_t;

typedef struct {               /* contractd -> verdictd */
    uint32_t ok;               /* 1 = candidate satisfies the contract */
    uint32_t hard;             /* 1 = a hard rule is already broken (early reject) */
    uint32_t n_viol;
    uint32_t cand_windows, anom_windows, base_windows, trained;
    int32_t  worst_z_x10;
    char     reason[128];
} reply_contract_t;

typedef struct {               /* reply to MT_FW_STATUS */
    uint32_t mode;
    uint8_t  validated[4];     /* major, minor, slot, valid */
    uint8_t  candidate[4];
    uint8_t  rejected[4];
    uint32_t n_drive, n_shadow, n_drop;
    uint32_t in_frames, out_frames, queue_drops;
} reply_status_t;

typedef struct {
    uint32_t n;
    uint32_t mode;             /* current fw_mode_t */
    uint32_t safe_defaults;    /* 1 = drivectl must hold last validated command */
    uint32_t pad;
    frame_t  f[BATCH_MAX];
} reply_pull_t;

#endif
