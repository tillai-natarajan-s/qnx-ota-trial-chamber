/*
 * librx - receiver library. Turns telematics frames into receiver state.
 * Linked into drivectl (real path) and shadow (trial chamber), so the SAME
 * code is exercised in both places.
 */
#ifndef LIBRX_H
#define LIBRX_H
#include "proto.h"

typedef struct {
    const char *name;
    uint8_t     gain_pct;      /* scales target speed */
    uint8_t     max_rpm;
} rx_profile_t;

typedef struct {
    /* telematics module identity (0x100) */
    uint8_t  tbm_ver_major, tbm_ver_minor, tbm_slot, tbm_health;
    uint32_t tbm_uptime_ms;
    uint64_t last_hb_ns;

    /* connectivity (0x1B0) */
    uint16_t gps_speed_kph_x10;
    uint8_t  link_quality, connected;

    /* update status (0x1F0) */
    uint8_t  upd_state, upd_ver_major, upd_ver_minor, upd_slot;

    /* last complete remote command (0x1A2) */
    int      cmd_valid;
    uint32_t req_id;
    uint8_t  drive_mode, eco, reverse, torque_pct;
    uint16_t speed_limit_kph, target_rpm, accel_rpm_s;
    const rx_profile_t *profile;
    uint32_t cmds_applied;

    /* multi-frame reassembly */
    uint8_t  mf_buf[RC_FRAMES * RC_LEN];
    uint8_t  mf_have;          /* number of frames received for current message */

    /* counters */
    uint32_t frames_in, unknown_ids;
} rx_state_t;

void rx_init(rx_state_t *rx);
void rx_feed(rx_state_t *rx, const frame_t *f);

#endif
