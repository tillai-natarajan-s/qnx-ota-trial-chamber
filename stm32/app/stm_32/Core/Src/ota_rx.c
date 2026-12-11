/*
 * ota_rx.c - OTA image receiver (USART2) for the A/B bootloader.
 *
 * Frame:  C3 | type | len_lo len_hi | payload | crc16_hi crc16_lo
 *         CRC-16/CCITT-FALSE over type,len,payload.   Reply type = type|0x80.
 * Host -> device types:
 *   01 BEGIN  slot u8, ver_major u8, ver_minor u8, rsvd u8, len u32, crc32 u32
 *   02 DATA   offset u32 + up to 128 bytes (word multiple)
 *   03 END    flags u8 (bit0 = reset after reply)
 *   04 ABORT
 *   05 INFO
 *   06 ACCEPT
 *   07 ROLLBACK
 * Reply payload: status u8 (+ extras). DATA -> next_offset u32.
 *   INFO -> running, active, stateA, stateB, trials, variant.
 * Stop-and-wait: flash erase/program stalls the CPU, so the host must wait
 * for each reply. Telemetry is paused while a session is active.
 */
#include "main.h"
#include "usart.h"
#include "ota_rx.h"
#include "boot_ctl.h"
#include "pi_link.h"
#include <string.h>

extern const uint8_t ota_fw_variant;
#define OTA_SOF        0xC3u
#define T_BEGIN        0x01u
#define T_DATA         0x02u
#define T_END          0x03u
#define T_ABORT        0x04u
#define T_INFO         0x05u
#define T_ACCEPT       0x06u
#define T_ROLLBACK     0x07u

#define ST_OK          0u
#define ST_BAD_STATE   1u
#define ST_BAD_ARGS    2u
#define ST_FLASH_ERR   3u
#define ST_CRC         4u
#define ST_OFFSET      5u
#define ST_BAD_IMAGE   6u

#define MAX_PAYLOAD    140u
#define RX_RING        1024u            /* power of two */
#define IDLE_TIMEOUT_MS 5000u
#define BYTE_TIMEOUT_MS 200u

/* ---- RX ring buffer filled by the USART2 interrupt ---- */
static volatile uint8_t  ring[RX_RING];
static volatile uint16_t ring_head, ring_tail;
static volatile uint32_t ring_overrun;

void USART2_IRQHandler(void)
{
    uint32_t sr = USART2->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE)) {
        uint8_t b = (uint8_t)USART2->DR;      /* SR read then DR read clears ORE */
        uint16_t next = (uint16_t)((ring_head + 1u) & (RX_RING - 1u));
        if (next != ring_tail) { ring[ring_head] = b; ring_head = next; }
        else ring_overrun++;
    }
}

static int ring_get(uint8_t *b)
{
    if (ring_tail == ring_head) return 0;
    *b = ring[ring_tail];
    ring_tail = (uint16_t)((ring_tail + 1u) & (RX_RING - 1u));
    return 1;
}

/* ---- CRC-16/CCITT-FALSE ---- */
static uint16_t crc16(const uint8_t *p, uint32_t n)
{
    uint16_t crc = 0xFFFFu;
    while (n--) {
        crc ^= (uint16_t)((uint16_t)(*p++) << 8);
        for (int i = 0; i < 8; i++)
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
    }
    return crc;
}

/* ---- session ---- */
static struct {
    uint8_t  active;
    uint8_t  target;
    uint8_t  ver_major, ver_minor;
    uint32_t len, crc32, offset;
    uint32_t last_ms;
} S;

unsigned ota_running_slot(void)
{
    return (SCB->VTOR >= BOOT_SLOT_B_BASE) ? BOOT_SLOT_B : BOOT_SLOT_A;
}

int ota_session_active(void) { return S.active; }

uint8_t ota_update_state(void)
{
    boot_ctl_t c;
    boot_ctl_load(&c);
    unsigned r = ota_running_slot();
    if (c.state[r] == SLOT_PENDING) return 2;
    if (c.state[r ^ 1u] == SLOT_NEW) return 1;
    if (c.state[r] == SLOT_VALID) return 3;
    return 0;
}

/* ---- reply ---- */
static void reply(uint8_t type, const uint8_t *pl, uint16_t n)
{
    uint8_t f[4 + 16 + 2];
    f[0] = OTA_SOF; f[1] = (uint8_t)(type | 0x80u);
    f[2] = (uint8_t)n; f[3] = (uint8_t)(n >> 8);
    memcpy(&f[4], pl, n);
    uint16_t c = crc16(&f[1], (uint32_t)(3u + n));
    f[4 + n] = (uint8_t)(c >> 8); f[5 + n] = (uint8_t)c;
    HAL_UART_Transmit(&huart2, f, (uint16_t)(6u + n), 100);
}

static void reply_status(uint8_t type, uint8_t st)
{
    reply(type, &st, 1);
}

/* ---- flash ---- */
static int flash_erase_slot(unsigned slot)
{
    FLASH_EraseInitTypeDef e;
    uint32_t err = 0;
    e.TypeErase    = FLASH_TYPEERASE_SECTORS;
    e.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    e.Banks        = 0;
    if (slot == BOOT_SLOT_A) { e.Sector = FLASH_SECTOR_1; e.NbSectors = 3; }
    else                     { e.Sector = FLASH_SECTOR_4; e.NbSectors = 1; }
    HAL_FLASH_Unlock();
    HAL_StatusTypeDef r = HAL_FLASHEx_Erase(&e, &err);
    HAL_FLASH_Lock();
    return (r == HAL_OK) ? 0 : -1;
}

static int flash_write(uint32_t addr, const uint8_t *src, uint32_t n)
{
    HAL_StatusTypeDef r = HAL_OK;
    HAL_FLASH_Unlock();
    for (uint32_t i = 0; i < n && r == HAL_OK; i += 4u) {
        uint32_t w;
        memcpy(&w, src + i, 4);
        r = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + i, w);
    }
    HAL_FLASH_Lock();
    return (r == HAL_OK) ? 0 : -1;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- command handlers ---- */
static void do_begin(const uint8_t *p, uint16_t n)
{
    boot_ctl_t c;
    if (n != 12u) { reply_status(T_BEGIN, ST_BAD_ARGS); return; }
    uint8_t  slot = p[0];
    uint32_t len = rd32(p + 4), crc = rd32(p + 8);
    if (slot > 1u || len == 0u || (len & 3u) ||
        len > boot_slot_size(slot) - BOOT_SLOT_HDR_SIZE) { reply_status(T_BEGIN, ST_BAD_ARGS); return; }
    boot_ctl_load(&c);
    if (slot == ota_running_slot() || slot == c.active) { reply_status(T_BEGIN, ST_BAD_STATE); return; }
    if (flash_erase_slot(slot) != 0) { reply_status(T_BEGIN, ST_FLASH_ERR); return; }
    c.state[slot] = SLOT_EMPTY;               /* sector is blank now */
    boot_ctl_store(&c);
    S.active = 1; S.target = slot;
    S.ver_major = p[1]; S.ver_minor = p[2];
    S.len = len; S.crc32 = crc; S.offset = 0;
    reply_status(T_BEGIN, ST_OK);
}

static void do_data(const uint8_t *p, uint16_t n)
{
    uint8_t r[5];
    if (!S.active) { r[0] = ST_BAD_STATE; memset(&r[1], 0, 4); reply(T_DATA, r, 5); return; }
    uint32_t off = (n >= 4u) ? rd32(p) : 0xFFFFFFFFu;
    uint32_t cnt = (n >= 4u) ? (uint32_t)(n - 4u) : 0u;
    uint8_t st = ST_OK;
    if (n < 8u || (cnt & 3u) || cnt > 128u || (off & 3u)) st = ST_BAD_ARGS;
    else if (off != S.offset) st = ST_OFFSET;
    else if (off + cnt > S.len) st = ST_BAD_ARGS;
    else if (flash_write(boot_slot_base(S.target) + BOOT_SLOT_HDR_SIZE + off, p + 4, cnt) != 0) st = ST_FLASH_ERR;
    else S.offset += cnt;
    r[0] = st;
    r[1] = (uint8_t)S.offset; r[2] = (uint8_t)(S.offset >> 8);
    r[3] = (uint8_t)(S.offset >> 16); r[4] = (uint8_t)(S.offset >> 24);
    reply(T_DATA, r, 5);
}

static void do_end(const uint8_t *p, uint16_t n)
{
    boot_ctl_t c;
    if (!S.active || n != 1u) { reply_status(T_END, ST_BAD_STATE); return; }
    if (S.offset != S.len)    { reply_status(T_END, ST_OFFSET); return; }
    uint32_t base = boot_slot_base(S.target);
    uint32_t crc = boot_crc32((const void *)(base + BOOT_SLOT_HDR_SIZE), S.len);
    if (crc != S.crc32) { reply_status(T_END, ST_CRC); return; }
    slot_header_t h;
    h.magic = SLOT_HDR_MAGIC;
    h.version = ((uint32_t)S.ver_major << 8) | S.ver_minor;
    h.image_len = S.len;
    h.image_crc32 = S.crc32;
    if (flash_write(base, (const uint8_t *)&h, sizeof h) != 0) { reply_status(T_END, ST_FLASH_ERR); return; }
    if (boot_image_check((const uint8_t *)base, base, boot_slot_size(S.target)) != 0) {
        reply_status(T_END, ST_BAD_IMAGE); return;
    }
    boot_ctl_load(&c);
    boot_mark_new(&c, S.target);
    boot_ctl_store(&c);
    S.active = 0;
    reply_status(T_END, ST_OK);
    if (p[0] & 1u) { HAL_Delay(50); NVIC_SystemReset(); }
}

void ota_guard_cmd(uint8_t cmd)
{
    boot_ctl_t c;
    boot_ctl_load(&c);
    if (cmd == 1u) { boot_commit(&c, ota_running_slot()); boot_ctl_store(&c); }
    else if (cmd == 2u) {
        if (boot_rollback(&c, ota_running_slot()) == 0) {
            boot_ctl_store(&c);
            HAL_Delay(50);
            NVIC_SystemReset();
        }
    }
}

static void do_info(void)
{
    boot_ctl_t c;
    uint8_t r[7];
    boot_ctl_load(&c);
    r[0] = ST_OK; r[1] = (uint8_t)ota_running_slot(); r[2] = (uint8_t)c.active;
    r[3] = (uint8_t)c.state[0]; r[4] = (uint8_t)c.state[1];
    r[5] = (uint8_t)c.trials; r[6] = ota_fw_variant;
    reply(T_INFO, r, 7);
}

static void dispatch(uint8_t type, const uint8_t *p, uint16_t n)
{
    boot_ctl_t c;
    switch (type) {
    case T_BEGIN: do_begin(p, n); break;
    case T_DATA:  do_data(p, n);  break;
    case T_END:   do_end(p, n);   break;
    case T_ABORT: S.active = 0; reply_status(T_ABORT, ST_OK); break;
    case T_INFO:  do_info();      break;
    case T_ACCEPT:
        boot_ctl_load(&c);
        if (c.state[ota_running_slot()] != SLOT_PENDING) { reply_status(T_ACCEPT, ST_BAD_STATE); break; }
        reply_status(T_ACCEPT, ST_OK);
        ota_guard_cmd(1);
        break;
    case T_ROLLBACK:
        boot_ctl_load(&c);
        if (c.state[ota_running_slot()] != SLOT_PENDING) { reply_status(T_ROLLBACK, ST_BAD_STATE); break; }
        reply_status(T_ROLLBACK, ST_OK);
        ota_guard_cmd(2);
        break;
    default: break;
    }
}

/* ---- frame parser ---- */
static uint8_t  pbuf[MAX_PAYLOAD];
static uint8_t  pstate, ptype;
static uint16_t plen, pidx;
static uint8_t  crc_hi;
static uint32_t pbyte_ms;

void ota_init(void)
{
    ring_head = ring_tail = 0;
    memset(&S, 0, sizeof S);
    USART2->CR1 |= USART_CR1_RXNEIE;
    NVIC_SetPriority(USART2_IRQn, 1);
    NVIC_EnableIRQ(USART2_IRQn);
}

void ota_poll(void)
{
    uint8_t b;
    uint32_t now = HAL_GetTick();

    if (S.active && (uint32_t)(now - S.last_ms) > IDLE_TIMEOUT_MS) S.active = 0;
    if (pstate && (uint32_t)(now - pbyte_ms) > BYTE_TIMEOUT_MS) pstate = 0;

    while (ring_get(&b)) {
        pbyte_ms = HAL_GetTick();
        switch (pstate) {
        case 0: if (b == OTA_SOF) pstate = 1;
                else pi_link_feed_vcp(b);          /* between OTA frames: 0x7E0 guard command from the laptop */
                break;
        case 1: ptype = b; pstate = 2; break;
        case 2: plen = b; pstate = 3; break;
        case 3: plen |= (uint16_t)((uint16_t)b << 8); pidx = 0;
                if (plen > MAX_PAYLOAD) pstate = 0;
                else pstate = plen ? 4 : 5;
                break;
        case 4: pbuf[pidx++] = b; if (pidx == plen) pstate = 5; break;
        case 5: crc_hi = b; pstate = 6; break;
        case 6: {
            uint8_t hdr[3] = { ptype, (uint8_t)plen, (uint8_t)(plen >> 8) };
            uint16_t c = 0xFFFFu;
            /* CRC over type,len,payload */
            uint8_t tmp[3 + MAX_PAYLOAD];
            memcpy(tmp, hdr, 3); memcpy(tmp + 3, pbuf, plen);
            c = crc16(tmp, 3u + plen);
            pstate = 0;
            if (c == (uint16_t)(((uint16_t)crc_hi << 8) | b)) {
                S.last_ms = HAL_GetTick();
                dispatch(ptype, pbuf, plen);
                S.last_ms = HAL_GetTick();
            }
            break; }
        default: pstate = 0; break;
        }
    }
}
