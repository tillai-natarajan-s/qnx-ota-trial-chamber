/*
 * pi_link.h - second serial link to the Raspberry Pi (USART1, PA9 TX / PA10 RX, 115200 8N1).
 *   - mirrors every telemetry frame (so the Pi's uart_gw sees what USART2 sees)
 *   - receives the guard's 0x7E0 ACCEPT / ROLLBACK and applies it (ota_guard_cmd)
 *   - the same 0x7E0 frame is also accepted on USART2 (the USB cable), so the logic can be
 *     tested with the Nucleo alone: python guard_send.py COM15 rollback 3 0
 * Nucleo-64 Arduino header: PA9 = D8, PA10 = D2. Wire Pi TX -> PA10, Pi RX <- PA9, common GND.
 */
#ifndef PI_LINK_H
#define PI_LINK_H
#include <stdint.h>

void     pi_link_init(uint8_t running_ver_major, uint8_t running_ver_minor);
void     pi_link_tx(const uint8_t *wire, uint16_t len);   /* blocking, errors ignored (Pi may be absent) */
void     pi_link_feed_vcp(uint8_t b);                     /* bytes from USART2 (ST-LINK USB) that are not OTA frames */
void     pi_link_poll(void);                              /* call every main-loop pass */
uint32_t pi_link_guard_applied(void);                     /* ACCEPT/ROLLBACK commands acted on */
uint32_t pi_link_guard_ignored(void);                     /* valid frames ignored (stale version) */
#endif
