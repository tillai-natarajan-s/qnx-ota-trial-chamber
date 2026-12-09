#include "boot_ctl.h"

/* Backup register map */
#define BKP_MAGIC   0u
#define BKP_ACTIVE  1u
#define BKP_STATE_A 2u
#define BKP_STATE_B 3u
#define BKP_TRIALS  4u
#define BKP_CHECK   5u
#define BKP_MAGIC_V 0xB007C0DEu
#define BKP_CHECK_K 0xA5A5F00Fu

uint32_t boot_slot_base(unsigned s) { return s == BOOT_SLOT_A ? BOOT_SLOT_A_BASE : BOOT_SLOT_B_BASE; }
uint32_t boot_slot_size(unsigned s) { return s == BOOT_SLOT_A ? BOOT_SLOT_A_SIZE : BOOT_SLOT_B_SIZE; }
uint32_t boot_image_base(unsigned s) { return boot_slot_base(s) + BOOT_SLOT_HDR_SIZE; }

uint32_t boot_crc32(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    while (len--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; i++)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t check_word(const boot_ctl_t *c)
{
    return c->active ^ (c->state[0] << 8) ^ (c->state[1] << 16) ^ (c->trials << 24) ^ BKP_CHECK_K;
}

static void factory(boot_ctl_t *c)
{
    c->active = BOOT_SLOT_A;
    c->state[BOOT_SLOT_A] = SLOT_VALID;
    c->state[BOOT_SLOT_B] = SLOT_EMPTY;
    c->trials = 0;
}

void boot_ctl_store(const boot_ctl_t *c)
{
    boot_bkp_write(BKP_ACTIVE, c->active);
    boot_bkp_write(BKP_STATE_A, c->state[0]);
    boot_bkp_write(BKP_STATE_B, c->state[1]);
    boot_bkp_write(BKP_TRIALS, c->trials);
    boot_bkp_write(BKP_CHECK, check_word(c));
    boot_bkp_write(BKP_MAGIC, BKP_MAGIC_V);        /* written last = commit point */
}

int boot_ctl_load(boot_ctl_t *c)
{
    int ok = (boot_bkp_read(BKP_MAGIC) == BKP_MAGIC_V);
    if (ok) {
        c->active   = boot_bkp_read(BKP_ACTIVE);
        c->state[0] = boot_bkp_read(BKP_STATE_A);
        c->state[1] = boot_bkp_read(BKP_STATE_B);
        c->trials   = boot_bkp_read(BKP_TRIALS);
        ok = (c->active <= 1u) && (c->state[0] <= SLOT_INVALID) && (c->state[1] <= SLOT_INVALID)
             && (boot_bkp_read(BKP_CHECK) == check_word(c));
    }
    if (!ok) {
        factory(c);
        boot_ctl_store(c);
        return 1;
    }
    return 0;
}

unsigned boot_select(boot_ctl_t *c, boot_check_fn check, int *reverted)
{
    unsigned act = c->active, other = 1u - act;
    *reverted = 0;

    if (c->state[other] == SLOT_NEW) {                 /* first boot of a new image */
        c->state[other] = SLOT_PENDING;
        c->trials = 0;
    }
    if (c->state[other] == SLOT_PENDING) {
        if (c->trials >= BOOT_MAX_TRIALS || check(other) != 0) {
            c->state[other] = SLOT_INVALID;            /* give up: revert */
            c->trials = 0;
            *reverted = 1;
            return act;
        }
        c->trials++;                                   /* trial boot, not committed */
        return other;
    }
    if (check(act) != 0 && c->state[other] == SLOT_VALID && check(other) == 0) {
        c->active = other;                             /* active image corrupt: use the other */
        return other;
    }
    return act;
}

int boot_mark_new(boot_ctl_t *c, unsigned target)
{
    if (target > 1u || target == c->active) return -1; /* only the inactive slot */
    c->state[target] = SLOT_NEW;
    c->trials = 0;
    return 0;
}

int boot_commit(boot_ctl_t *c, unsigned running)
{
    if (running > 1u || c->state[running] != SLOT_PENDING) return -1;
    c->state[running] = SLOT_VALID;
    c->state[1u - running] = SLOT_INVALID;             /* old image retired */
    c->active = running;
    c->trials = 0;
    return 0;
}

int boot_rollback(boot_ctl_t *c, unsigned running)
{
    if (running > 1u || running == c->active || c->state[running] != SLOT_PENDING) return -1;
    c->state[running] = SLOT_INVALID;
    c->trials = 0;
    return 0;
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int boot_image_check(const uint8_t *slot_ptr, uint32_t slot_base, uint32_t slot_size)
{
    const uint8_t *img = slot_ptr + BOOT_SLOT_HDR_SIZE;
    uint32_t sp = rd32(img), rv = rd32(img + 4);

    if (rd32(slot_ptr) == SLOT_HDR_MAGIC) {            /* header present: verify image */
        uint32_t len = rd32(slot_ptr + 8), crc = rd32(slot_ptr + 12);
        if (len == 0 || len > slot_size - BOOT_SLOT_HDR_SIZE) return -1;
        if (boot_crc32(img, len) != crc) return -2;
    }
    if (sp < BOOT_RAM_BASE || sp > BOOT_RAM_END) return -3;          /* stack pointer in RAM */
    if (!(rv & 1u)) return -4;                                        /* Thumb bit */
    if (rv < slot_base + BOOT_SLOT_HDR_SIZE || rv >= slot_base + slot_size) return -5;
    return 0;
}
