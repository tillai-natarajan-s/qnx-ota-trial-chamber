/*
 * boot_ctl.h - A/B boot control shared by the bootloader and the application.
 * Follows Technical Report v2, section 9.13 (Table 21):
 *   Bootloader  sector 0       16 KB  0x0800_0000
 *   Slot A      sectors 1-3    48 KB  0x0800_4000   (committed image, v1 at start)
 *   Slot B      sector 4       64 KB  0x0801_0000   (newly received image)
 *   Boot control = RTC backup registers + slot headers.
 *
 * Slot layout: [ header 0x400 bytes ][ application image ... ]
 *   The application's vector table is at slot_base + 0x400 (512-byte aligned).
 *
 * Image states: EMPTY -> NEW -> PENDING -> VALID | INVALID
 *   NEW      received and CRC-checked, not yet booted
 *   PENDING  trial boot: running but NOT committed
 *   VALID    committed (only after the Pi's ACCEPT, 0x7E0)
 *   INVALID  rolled back / failed
 * If a PENDING image is booted twice without being committed, the
 * bootloader reverts to the previous VALID slot by itself.
 */
#ifndef BOOT_CTL_H
#define BOOT_CTL_H
#include <stdint.h>

#define BOOT_SLOT_A        0u
#define BOOT_SLOT_B        1u

#define BOOT_SLOT_A_BASE   0x08004000u
#define BOOT_SLOT_A_SIZE   0x0000C000u     /* 48 KB */
#define BOOT_SLOT_B_BASE   0x08010000u
#define BOOT_SLOT_B_SIZE   0x00010000u     /* 64 KB */
#define BOOT_SLOT_HDR_SIZE 0x00000400u     /* header area before the image */
#define BOOT_MAX_TRIALS    2u              /* uncommitted boots before auto-revert */

#define BOOT_RAM_BASE      0x20000000u
#define BOOT_RAM_END       0x20008000u     /* 32 KB */

typedef enum {
    SLOT_EMPTY = 0, SLOT_NEW = 1, SLOT_PENDING = 2, SLOT_VALID = 3, SLOT_INVALID = 4
} slot_state_t;

/* Written once into the slot when an image is received (flash, erased sector) */
#define SLOT_HDR_MAGIC     0x31424F54u     /* "TOB1" */
typedef struct {
    uint32_t magic;
    uint32_t version;       /* (major << 8) | minor */
    uint32_t image_len;     /* bytes of image after the header */
    uint32_t image_crc32;   /* CRC-32 (IEEE) of those bytes */
} slot_header_t;

/* Boot control block, mirrored in RTC backup registers */
typedef struct {
    uint32_t active;        /* committed slot: BOOT_SLOT_A / BOOT_SLOT_B */
    uint32_t state[2];      /* slot_state_t per slot */
    uint32_t trials;        /* uncommitted trial boots of the PENDING slot */
} boot_ctl_t;

/* Backup-register access is supplied by the platform (boot_hw.c) or the test */
uint32_t boot_bkp_read(unsigned idx);
void     boot_bkp_write(unsigned idx, uint32_t v);

uint32_t boot_slot_base(unsigned slot);
uint32_t boot_slot_size(unsigned slot);
uint32_t boot_image_base(unsigned slot);          /* slot base + header size */

uint32_t boot_crc32(const void *data, uint32_t len);

/* Load from backup registers. Returns 1 if they were invalid and the factory
 * default (slot A = VALID, slot B = EMPTY) was created. */
int  boot_ctl_load(boot_ctl_t *c);
void boot_ctl_store(const boot_ctl_t *c);

/* Bootloader: decide which slot to run. check(slot) returns 0 if the slot's
 * image is bootable. *reverted = 1 if a pending image was given up. */
typedef int (*boot_check_fn)(unsigned slot);
unsigned boot_select(boot_ctl_t *c, boot_check_fn check, int *reverted);

/* Application side */
int boot_mark_new(boot_ctl_t *c, unsigned target);    /* image received into target */
int boot_commit(boot_ctl_t *c, unsigned running);     /* ACCEPT: running image -> VALID */
int boot_rollback(boot_ctl_t *c, unsigned running);   /* ROLLBACK: running image -> INVALID */

/* Image check on memory at 'slot_ptr' (slot base). 0 = ok.
 * If a slot header is present its length and CRC-32 are verified; otherwise
 * (factory image flashed by the debugger) only the vector table is sanity-checked. */
int boot_image_check(const uint8_t *slot_ptr, uint32_t slot_base, uint32_t slot_size);

#endif
