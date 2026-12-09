# STM32 bench test log (Nucleo-F410RB, telematics module)

Tester: Srikanth R S. Board: Nucleo-F410RB, USART2 / ST-LINK VCP, 115200 8N1. Frames decoded with `decode_serial.py`, OTA driven with `ota_send.py`.

## 1. Telemetry variants (CRC-16/CCITT-FALSE, frame format per proto.h)

| Test | Variant | Result |
|---|---|---|
| T1 | v1 known-good (slot A, COMMITTED) | 185 good frames in 10 s, 0 bad; 0x1A2 = 4 frames per command; target 60 rpm / accel 30 |
| T2 | v2 (drops frame 2 of 0x1A2 every 3rd cmd) | frames valid; 3-frame commands seen as designed |
| T3 | v3 good update | frames valid |
| T4 | v4 (120 rpm / accel 500) | frames valid; values as designed |
| T5 | v5 (0x1B0 every 20 ms, jumpy speed) | frames valid; ~50 frames/s on 0x1B0 |

## 2. A/B bootloader (stage A)

| Test | Procedure | Result |
|---|---|---|
| T6 | Bootloader (16 KB, 0x08000000) + v1 in slot A (0x08004400), power-cycle without debugger | first attempt: 0 bytes (PRIMASK left disabled across jump). Fixed: `__enable_irq()` before jump. Retest: 190 good frames, 0 bad, v1.0 slot 0 |

## 3. OTA receive and trial boot

| Test | Procedure | Result |
|---|---|---|
| T7 | `--info` on v1 | running A, active A, A=VALID B=EMPTY, trials 0, variant v1 |
| T8 | Send v3 (15,652 B, CRC-32 C1B3A7C5) to slot B, `--reset` | CRC verified, header written, marked NEW, board reset |
| T9 | `--info` after reset | running B, active A, A=VALID B=PENDING, trials 1, variant v3 (trial boot, not committed) |
| T10 | Decode telemetry from the trial image in slot B | 187 good frames, 0 bad; heartbeat v3.0 slot 1; 0x1F0 state=2 (PENDING) |
| T11 | `--rollback` while v3 PENDING | board reset to slot A: running A, active A, A=VALID B=INVALID, variant v1 |
| T12 | Re-send v3, `--accept` | running B, active B, A=INVALID B=VALID, variant v3; heartbeat v3.0 slot 1, 0x1F0 state=3 (COMMITTED); 185 good frames, 0 bad on clean rerun (one bad frame seen on the first capture right after port open, not reproduced) |
| T13 | Power-cycle, send v3 (PENDING, trials 1), RESET twice with no ACCEPT | after reset 1: running B, trials 2; after reset 2: running A, active A, A=VALID B=INVALID, trials 0, variant v1 (automatic fallback) |

## 4. v2 fault family (FW_VARIANT 2, build-time FW_FAULT; heartbeat minor = fault - 1)

| Test | Fault | Result (10 s capture, slot A, flashed from CubeIDE) |
|---|---|---|
| T14 | v2a missing frame (original v2) | verified earlier: 0x1A2 command frame 2 dropped every 3rd command |
| T15 | v2b rate burst | v2.1; 0x1B0 = 112 frames (~11/s, normal 51); all frames valid |
| T16 | v2c out-of-range value | v2.2; target_rpm = 400 (legal 0..120); all frames valid at protocol level |
| T17 | v2d wrong sequence | v2.3; 0x100 seq gaps = 11 (SEQ jump every 10th heartbeat); other IDs clean |
| T18 | v2e stuck/silent | v2.4; heartbeat stops 10 s after boot: 60 frames in first capture, then 0x100 absent while 0x1A2/0x1B0/0x1F0 continue |
| T19 | v2f malformed length | v2.5; bad_frames = 5, 0x100 seq gaps = 5 (every 20th heartbeat has LEN = 12) |

Note: on the first capture after opening the COM port a single bad frame / one seq gap per ID can appear (port-open glitch on the host side); a clean re-run shows 0.

## Known limitation
Boot state lives in RTC backup registers (per Technical Report v2). A full power loss clears them; the board then boots slot A and the slot B image must be sent again.
