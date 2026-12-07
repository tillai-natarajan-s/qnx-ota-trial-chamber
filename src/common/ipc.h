/* ipc.h - QNX message-passing interface between guard processes */
#ifndef IPC_H
#define IPC_H
#include <stdint.h>
#include <sys/iomsg.h>
#include "proto.h"

/* names registered with name_attach() -> /dev/name/local/<name> */
#define NAME_FIREWALL  "otg_fw"

/* message types: must be > _IO_MAX so they never clash with I/O messages */
#define MT_FRAME_BATCH  (_IO_MAX + 0x100)   /* uart_gw  -> firewall   */
#define MT_FW_PULL      (_IO_MAX + 0x101)   /* drivectl -> firewall   */
#define MT_FW_SETMODE   (_IO_MAX + 0x102)   /* verdictd -> firewall   */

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
} msg_setmode_t;

typedef struct {
    uint32_t n;
    uint32_t mode;             /* current fw_mode_t */
    uint32_t safe_defaults;    /* 1 = drivectl must hold last validated command */
    uint32_t pad;
    frame_t  f[BATCH_MAX];
} reply_pull_t;

#endif
