/*
 * librx.c - receiver library
 *
 * DELIBERATE LATENT DEFECT (this is the point of the demonstrator):
 * The 0x1A2 reassembly treats "the last frame index arrived" as "the message
 * is complete". It never checks that every frame index was received. With the
 * v1 sender that assumption always holds. With the v2 sender, which sometimes
 * omits frame 2, the profile_id byte stays 0 and the profile table lookup
 * returns NULL, which is then dereferenced -> SIGSEGV in whichever process runs
 * librx. This mirrors the Jeep 25V710 failure class: a receiver that was
 * correct for the traffic it was designed against, and wrong for new traffic.
 *
 * Build with -DLIBRX_FIXED to compile the corrected check (for comparison).
 */
#include <string.h>
#include "librx.h"

static const rx_profile_t PROF_COMFORT = { "comfort", 80,  90 };
static const rx_profile_t PROF_NORMAL  = { "normal", 100, 110 };
static const rx_profile_t PROF_SPORT   = { "sport",  110, 120 };

/* index 0 is "no profile" by design */
static const rx_profile_t *const PROFILES[4] = { NULL, &PROF_COMFORT, &PROF_NORMAL, &PROF_SPORT };

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

void rx_init(rx_state_t *rx) { memset(rx, 0, sizeof *rx); }

static void apply_command(rx_state_t *rx)
{
    const uint8_t *m = rx->mf_buf;
    /* frame 0 */
    rx->req_id          = le32(&m[0]);
    rx->drive_mode      = m[4];
    rx->eco             = m[5];
    rx->speed_limit_kph = le16(&m[6]);
    /* frame 1 */
    rx->target_rpm      = le16(&m[8]);
    rx->accel_rpm_s     = le16(&m[10]);
    rx->reverse         = m[12] & 1;
    /* frame 2 */
    uint8_t pid         = m[16];
    rx->torque_pct      = m[17];

    const rx_profile_t *volatile p = PROFILES[pid & 3];   /* volatile: keep the load as written */
    /* latent assumption: profile_id is always 1..3 because frame 2 is always present */
    uint16_t limit = p->max_rpm;                   /* NULL dereference when pid == 0 */
    uint16_t rpm = (uint16_t)(rx->target_rpm * p->gain_pct / 100u);
    rx->target_rpm = rpm > limit ? limit : rpm;
    rx->profile = p;
    rx->cmd_valid = 1;
    rx->cmds_applied++;
}

static void on_remote_cmd(rx_state_t *rx, const frame_t *f)
{
    uint8_t idx = MF_INDEX(f->mf), total = MF_TOTAL(f->mf);
    if (total != RC_FRAMES || idx >= RC_FRAMES) return;

    if (idx == 0) {                                /* start of a new message */
        memset(rx->mf_buf, 0, sizeof rx->mf_buf);
        rx->mf_have = 0;
    }
    memcpy(&rx->mf_buf[idx * RC_LEN], f->data, RC_LEN);
    rx->mf_have++;

#ifdef LIBRX_FIXED
    if (idx == total - 1) {
        if (rx->mf_have == total) apply_command(rx);   /* only when every frame arrived */
        rx->mf_have = 0;
    }
#else
    if (idx == total - 1) {                        /* DEFECT: last index == complete */
        apply_command(rx);
        rx->mf_have = 0;
    }
#endif
}

void rx_feed(rx_state_t *rx, const frame_t *f)
{
    rx->frames_in++;
    switch (f->id) {
    case ID_TBM_HEARTBEAT:
        if (f->len >= HB_LEN) {
            rx->tbm_ver_major = f->data[0];
            rx->tbm_ver_minor = f->data[1];
            rx->tbm_uptime_ms = le32(&f->data[2]);
            rx->tbm_health    = f->data[6];
            rx->tbm_slot      = f->data[7];
            rx->last_hb_ns    = f->t_ns;
        }
        break;
    case ID_CONN_STATUS:
        if (f->len >= CS_LEN) {
            rx->gps_speed_kph_x10 = le16(&f->data[0]);
            rx->link_quality      = f->data[2];
            rx->connected         = f->data[3];
        }
        break;
    case ID_UPDATE_STATUS:
        if (f->len >= US_LEN) {
            rx->upd_state     = f->data[0];
            rx->upd_ver_major = f->data[1];
            rx->upd_ver_minor = f->data[2];
            rx->upd_slot      = f->data[3];
        }
        break;
    case ID_REMOTE_CMD:
        on_remote_cmd(rx, f);
        break;
    default:
        rx->unknown_ids++;
        break;
    }
}
