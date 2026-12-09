/* ota_rx.h - receive an image over USART2 into the inactive slot (trial-boot OTA). */
#ifndef OTA_RX_H
#define OTA_RX_H
#include <stdint.h>

void     ota_init(void);             /* call once after MX_USART2_UART_Init() */
void     ota_poll(void);             /* call every main-loop pass */
int      ota_session_active(void);   /* 1 while an image transfer is in progress */
unsigned ota_running_slot(void);     /* 0 = slot A, 1 = slot B (from SCB->VTOR) */
uint8_t  ota_update_state(void);     /* 0 IDLE, 1 DOWNLOADED, 2 PENDING, 3 COMMITTED */
void     ota_guard_cmd(uint8_t cmd); /* 1 ACCEPT, 2 ROLLBACK (0x7E0 from the Pi) */
#endif
