# STM32 update (Dec 10): Pi link, 0x7E0 guard commands, review fixes

## What changed
| File | Change |
|---|---|
| `stm32/app/stm_32/Core/Src/guard_rx.c`, `Inc/guard_rx.h` | NEW. Byte-fed parser for the Pi's 0x7E0 GUARD_CMD (ACCEPT / ROLLBACK). No HAL. |
| `.../Src/pi_link.c`, `Inc/pi_link.h` | NEW. USART1 (PA9 TX / PA10 RX, 115200 8N1): mirrors every telemetry frame to the Pi, receives 0x7E0, applies it with `ota_guard_cmd()`. A command is only acted on if its version matches the running image. |
| `.../Src/main.c` | 5 small edits: `#include "pi_link.h"`, `pi_link_tx()` after each `HAL_UART_Transmit`, `pi_link_init()` after `ota_init()`, `pi_link_poll()` in the loop, v2e silence at 4 s. |
| `tests/guard_rx_test.c` + Makefile `hosttest` line | NEW. Parser tested against the QNX side's own `frame_encode`. |
| `src/contractd/contract.[ch]` | R1 now detects a heartbeat that stops (before: never flagged). ML threshold 30% -> 20% of windows (catches intermittent bursts). |

## Wiring (Nucleo-F410RB <-> Raspberry Pi 5), common ground first
| Nucleo | Pi 5 header |
|---|---|
| PA9 (D8)  USART1 TX | GPIO15 / RXD (pin 10) |
| PA10 (D2) USART1 RX | GPIO14 / TXD (pin 8) |
| GND | GND (pin 6) |
3.3 V logic on both. Do NOT connect 5 V.

## CubeIDE steps
1. Copy the 4 new files into `Core/Src` and `Core/Inc`, replace `main.c`. Refresh the project.
2. Build for slot A (defaults) and flash. USART2 telemetry and `ota_send.py` work exactly as before.
3. Do not add USART1 in the .ioc: `pi_link.c` initialises it itself.

## Test with ONLY the Nucleo (no adapter, no Pi)
The 0x7E0 frame is accepted on USART2 as well as USART1, so the USB cable alone is enough.
(COM15 below = the Nucleo's ST-LINK port; use yours.)
1. Flash the new firmware (slot A, defaults). Normal check: `python tools/decode_serial.py COM15 10` -> v1.0 slot 0.
2. Push v3 into slot B and trial-boot it:
   `python tools/ota_send.py COM15 --slot 1 --version 3.0 --image images/v3_slotB.bin --reset`
   `python tools/ota_send.py COM15 --info`  -> running slot B, B=PENDING
3. Act as the Pi, ROLLBACK: `python tools/guard_send.py COM15 rollback 3 0`
   `python tools/ota_send.py COM15 --info`  -> running slot A, B=INVALID
4. Repeat step 2, then ACCEPT: `python tools/guard_send.py COM15 accept 3 0`
   `--info` -> running slot B, active B, B=VALID
5. Wrong version is ignored: repeat step 2, then `guard_send.py COM15 rollback 9 9` -> nothing happens (still PENDING).

## Later, on the Pi
Same frames arrive on USART1 (PA9/PA10) from QNX `uart_gw`. An optional USB-to-TTL adapter on PA9/PA10
(3.3 V only; adapter RX -> PA9, TX -> PA10, GND) can test that port from the laptop before the Pi arrives:
`python tools/guard_send.py <adapter port> rollback 3 0`.
