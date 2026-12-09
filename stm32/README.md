# STM32 telematics module (Nucleo-F410RB)

Firmware, A/B bootloader and OTA tools for the telematics module. Frame formats: `src/common/proto.h`.

## Layout
| Path | What |
|---|---|
| `stm32/app/stm_32/` | Application (CubeIDE project). Telemetry variants v1-v5, v2 fault family, OTA receiver |
| `stm32/bootloader/bootloader_new/` | A/B bootloader (CubeIDE project), 16 KB at 0x08000000 |
| `stm32/tools/ota_send.py` | Host tool: send an image, `--info`, `--accept`, `--rollback` |
| `stm32/images/` | Prebuilt slot B images: `v3_slotB.bin` (good update), `v2_slotB.bin` (bad update, missing frame) |
| `docs/stm32-test-log.md`, `docs/bench-outputs.txt` | Bench results |

Flash map: bootloader sector 0 (16 KB, 0x08000000); slot A sectors 1-3 (48 KB, 0x08004000); slot B sector 4 (64 KB, 0x08010000). Each slot has a 0x400-byte header area; the app vector table is at slot base + 0x400 (A: 0x08004400, B: 0x08010400).

## Build and flash (slot A, the committed image)
CubeIDE project `stm_32`, defaults: linker `FLASH ORIGIN = 0x08004400, LENGTH = 47K`, `VECT_TAB_OFFSET 0x00004400U`, `FW_VARIANT 1`.
1. Flash the bootloader first (project `bootloader_new`, Run).
2. Flash the app (project `stm_32`, Run). Unplug and replug USB so it boots through the bootloader.
3. Check: `python decode_serial.py COM15 10` -> `version=1.0 slot=0`.

## Variants (set at the top of `Core/Src/main.c`)
`FW_VARIANT` 1 known-good, 2 fault family, 3 good update, 4 sneaky (120 rpm, accel 500), 5 drift (0x1B0 every 20 ms).
With `FW_VARIANT 2`, `FW_FAULT` selects: 1 v2a missing frame, 2 v2b rate burst, 3 v2c out-of-range value, 4 v2d wrong sequence, 5 v2e silent heartbeat, 6 v2f malformed length. Heartbeat minor version = `FW_FAULT - 1`.

## Build a slot B image
1. `.ld`: `FLASH ORIGIN = 0x08010400, LENGTH = 63K`
2. `system_stm32f4xx.c`: `VECT_TAB_OFFSET 0x00010400U`
3. `main.c`: set `FW_VARIANT` (and `FW_FAULT`)
4. Project properties > C/C++ Build > Settings > MCU Post build outputs: tick "Convert to binary file"
5. Clean + Build only (do NOT Run). Take `Debug/stm_32.bin`.
6. Check: first two words must be a RAM stack pointer (0x2000xxxx) and a reset vector 0x0801xxxx.
7. Restore the slot A settings afterwards.

## OTA (USART2 / ST-LINK VCP, 115200 8N1)
```
python stm32/tools/ota_send.py COM15 --info
python stm32/tools/ota_send.py COM15 --slot 1 --version 3.0 --image stm32/images/v3_slotB.bin --reset
python stm32/tools/ota_send.py COM15 --accept      # commit the trial image
python stm32/tools/ota_send.py COM15 --rollback    # reject, back to the committed slot
```
Needs `python -m pip install pyserial`. Image states: EMPTY, NEW, PENDING (trial boot), VALID, INVALID.
An image is committed only on ACCEPT. If a PENDING image is booted twice without ACCEPT, the bootloader reverts to the previous valid slot by itself.
The OTA is stop-and-wait (flash erase and program stall the CPU); telemetry is paused during a transfer.

## Known limitations
- Boot state is kept in RTC backup registers (Technical Report v2). Losing all power clears it: the board then boots slot A and the slot B image must be sent again.
- Telemetry and OTA both use USART2 today. Telemetry on USART1 (PA9/PA10) for the Pi and the 0x7E0 ACCEPT/ROLLBACK frame handler are not implemented yet.
