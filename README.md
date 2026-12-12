# Receiver-Side Pre-Activation OTA Validation on QNX 8.0

A safety-critical vehicle controller that **vetoes a peer module's over-the-air (OTA) update before the update can affect it**. A QNX 8.0 trial chamber runs the new firmware's traffic through an isolated shadow receiver, a rule contract and an anomaly model. Bad updates are rolled back, good ones are committed, and the wheel never stops.

**Team ICONIC, CIT Chennai** · QNX Global Hackathon 2026 · Automotive & Mobility

---

## The problem
In a modern vehicle, a telematics module can receive an OTA update that is valid on its own terms but produces traffic that crashes a *different* ECU that depends on it. The receiving controller never had a say in the update. In real recalls of this failure class (for example NHTSA campaign 25V710), a telematics update led to loss of drive power in vehicles on the road.

Today the sender is validated, not the effect on the receiver. Our system flips that: **the receiver validates the update, on the vehicle, before activation.**

## What it does
1. The telematics module (STM32) installs an update into its inactive A/B slot and boots it as a **trial**.
2. On the QNX side, the **firewall** sees a new firmware identity and diverts that module's frames to an **isolated shadow process**. The real drive controller keeps holding the last validated command, so the wheel is unaffected.
3. For an 8 s window, the candidate's traffic is judged three ways:
   - **Shadow chamber:** the same receiver code as the drive controller (`librx`) runs on the candidate's frames. If it crashes, that is a REJECT.
   - **Contract (rules R1–R8):** heartbeat cadence, command completeness, period, value bounds, step limits, reserved bytes, identity stability, known IDs and lengths.
   - **Anomaly model:** an online Gaussian model of per-second traffic features, learned from validated traffic; a 6σ deviation is a REJECT.
4. `verdictd` decides **ACCEPT** or **REJECT** and sends the guard command (`0x7E0`) back over the UART. The STM32 bootloader then **commits** the new slot or **rolls back**.
5. Every decision is written as a **signed evidence bundle** (SHA-256 + HMAC-SHA256) and uploaded to the OEM server, where the dashboard shows the trial live.

## Where QNX is used
Everything on the vehicle side is a set of separate QNX 8.0 processes, and the safety argument rests on QNX features:

| QNX feature | How we use it |
|---|---|
| **Process isolation (microkernel)** | The candidate's traffic is parsed in `shadow`, a separate address space. When it faults (SIGSEGV), the kernel kills only `shadow`; `drivectl` keeps running. |
| **Message passing** (`name_attach`, `MsgSend`/`MsgReceive`, pulses) | `uart_gw` → `firewall` → `drivectl` / `shadow`; `verdictd` ↔ `contractd`; verdict → `uart_gw` → STM32. No shared memory between the guard and the drive path. |
| **Resource manager** | `step_rm` registers `/dev/step0`; it is the only path to the wheel (devctl `SET`, `SAFE`, `STATUS`; `cat /dev/step0` for status). |
| **Real-time scheduling** | `drivectl` and `step_rm` run `SCHED_FIFO` pinned to core 0 with runmasks; the guard processes run on cores 1–3. The step generator uses absolute-time `clock_nanosleep`. |
| **Watchdog behaviour** | `step_rm` drops to safe hold (15 rpm) if no command arrives for 50 ms. This is what happens in the baseline when the unguarded controller dies. |
| **Pi 5 BSP drivers** | `devc-serpl011-rpi5` (header UART to the STM32), `gpio-rp1` plus direct RP1 register access (STEP/DIR/EN), `msix-rp1`. |

## Results on real hardware
Raspberry Pi 5 running QNX 8.0, real STM32 Nucleo-F410RB updated over the air, NEMA17 stepper on an A4988 driven from Pi GPIO.

| Scenario | Verdict | Decided by | Time | Wheel |
|---|---|---|---|---|
| **Baseline, no guard**: v2 reaches the drive controller directly | — | — | — | Drive controller **dies**, wheel drops to safe hold |
| v2: drops frame 2 of every 3rd command (receiver crash) | **REJECT** | Shadow SIGSEGV + rule R2 | 5.9 s | 60 rpm, unchanged |
| v3: good update | **ACCEPT** | All rules pass, ML 0 of 7 windows | 8.0 s | 60 rpm, unchanged |
| v4: legal frames, unsafe values (120 rpm, accel 500) | **REJECT** | Rules R4 + R5 | 2.1 s | 60 rpm, unchanged |
| v5: legal values, connection status at 10× rate | **REJECT** | Anomaly model, 8 of 8 windows, z = 45.6 | 8.1 s | 60 rpm, unchanged |

After each REJECT the STM32 reported `running slot A … B=INVALID`. After the ACCEPT it reported `running slot B … B=VALID`. In every guarded trial `step_rm` reported `gaps=0`, so no command gap over 50 ms reached the wheel.

Step-pulse timing on the Pi: p99 jitter about 0.9 ms, max about 1.0 ms in normal runs (one 5.3 ms outlier observed). The QNX image runs at the default timer resolution; `ClockPeriod` is not available on it.

## Hardware
| Part | Role |
|---|---|
| Raspberry Pi 5 | QNX 8.0 vehicle computer: guard + drive controller |
| STM32 Nucleo-F410RB | Telematics module: firmware v1–v5, A/B bootloader, OTA receiver |
| A4988 + NEMA17, 12 V supply, 100 µF | Drive wheel (1/8 microstep, 1600 steps/rev) |
| Laptop | OEM server + dashboard; sends OTA images to the STM32 |

### Wiring
All grounds are common (Pi, A4988, 12 V supply, Nucleo).

| From | To |
|---|---|
| A4988 STEP / DIR / ENABLE | Pi pin 11 (GPIO17) / pin 13 (GPIO27) / pin 15 (GPIO22) |
| A4988 VDD, MS1, MS2 | Pi pin 1 (3.3 V) |
| A4988 GND (logic) | Pi pin 9 |
| A4988 RESET | A4988 SLEEP |
| A4988 VMOT / GND | 12 V + / − (100 µF across them) |
| Motor coils | 1A/1B, 2A/2B |
| Nucleo D8 (PA9, TX) | Pi pin 10 (GPIO15, RX) |
| Nucleo D2 (PA10, RX) | Pi pin 8 (GPIO14, TX) |
| Nucleo GND | Pi pin 6 |

## Software requirements
- **QNX SDP 8.0**, toolchain `qcc` (`gcc_ntoaarch64le` for the Pi, `gcc_ntox86_64` for the VM)
- **Target:** Raspberry Pi 5 with the QNX SDP 8.0 Quick Start Target Image (`com.qnx.qnx800.quickstart.rpi5`). An x86_64 QNX VM (`mkqnximage --type=vbox`) also works with a simulated wheel.
- **STM32CubeIDE** for the Nucleo (bootloader + application)
- **Python 3** with `fastapi`, `uvicorn` (server) and `pyserial` (OTA tool)

## Build
On Windows use **cmd**, not PowerShell.
```
C:\qnx800\qnxsdp-env.bat
make TARGET=aarch64le SIM=0            # Raspberry Pi 5, real GPIO  -> bin/aarch64le
make TARGET=aarch64le SIM=0 baseline   # Pi, no guard (comparison)  -> bin/aarch64le-mono
make                                   # x86_64 VM, simulated wheel -> bin/x86_64
make hosttest                          # unit tests on a Linux host (gcc)
```

### STM32
In STM32CubeIDE: **File → Import → Existing Projects into Workspace**, root `stm32/`, select `bootloader_new` and `stm_32`, and **untick "Copy projects into workspace"** (the firmware includes `src/common/proto.h` from the repo).
1. Flash `bootloader_new` (Run As → STM32 C/C++ Application).
2. Flash `stm_32` with `FW_VARIANT 1` (slot A), then power-cycle.
3. Update images for slot B (`v2`–`v5`) are prebuilt in `stm32/images/`. To rebuild them, see `stm32/README.md`.

## Run on the Raspberry Pi
1. **Copy** the binaries and the run script (QNX's sshd needs these cipher options):
   ```
   scp -o Ciphers=aes256-ctr -o MACs=hmac-sha2-256 bin\aarch64le\* config\run_day4.sh qnxuser@<pi-ip>:
   ```
2. **Start the OEM server** on the laptop:
   ```
   cd server
   python -m uvicorn app:app --host 0.0.0.0 --port 8000
   ```
   Open `http://localhost:8000`.
3. **On the Pi, as root**, enable the header UART:
   ```
   msix-rp1 -m set 25l
   gpio-rp1 set 14,15 a4
   devc-serpl011-rpi5 -b115200 -v -c50000000 -e -F -u1 0x1f00030000,185
   ```
4. **Start the guarded chain**, reading the real STM32 on `/dev/ser1`:
   ```
   cd /data/home/qnxuser
   chmod +x contractd drivectl evidence firewall shadow step_rm uart_gw verdictd
   tr -d '\r' < run_day4.sh | sed 's/QNX-VM-01/QNX-PI5-01/; s#uart_gw -g 1 & ;;#uart_gw -d /dev/ser1 \& ;;#' > r4real.sh
   sh r4real.sh live <laptop-ip>:8000
   ```
5. **Send an update** to the STM32 from the laptop (Nucleo USB = ST-LINK virtual COM port):
   ```
   python stm32/tools/ota_send.py COM15 --info
   python stm32/tools/ota_send.py COM15 --slot 1 --version 2.0 --image stm32/images/v2_slotB.bin --reset
   ```
   Watch the Pi terminal and the dashboard. Repeat with v4, v5 and v3.

`run_day4.sh` also has built-in software scenarios that need no STM32: `sh run_day4.sh reject|accept|sneaky|drift <server>`.

### Baseline (no guard)
Copy `bin/aarch64le-mono/*` and `config/run_baseline.sh` to a separate folder on the Pi, replace the generator with `-d /dev/ser1` as above, run it and send v2: the drive controller dies and the wheel drops to safe hold.

## Repository layout
| Path | Contents |
|---|---|
| `src/common` | Frame format (`proto.h`), IPC messages, firewall policy, SHA-256, frame parser |
| `src/librx` | Receiver library, linked into both `drivectl` and `shadow` |
| `src/drivectl` | Drive controller (core 0, SCHED_FIFO 60, 5 ms loop) |
| `src/step_rm` | Stepper resource manager `/dev/step0`; SIM or Pi 5 GPIO back-end |
| `src/uart_gw` | Serial gateway: frame validation, forwards to firewall, sends guard commands |
| `src/firewall` | NORMAL / TRIAL / ACTIVE_NEW; diverts candidate traffic |
| `src/shadow` | Trial chamber (isolated process, cores 1–3) |
| `src/contractd` | Rules R1–R8 + online anomaly model |
| `src/verdictd` | Trial manager: ACCEPT / REJECT, guard command, `verdicts.jsonl` |
| `src/evidence` | Signed evidence bundles; the only process with network access |
| `stm32/` | Bootloader, telematics firmware v1–v5 and fault family, OTA and guard tools, slot B images |
| `server/` | OEM server (FastAPI + SQLite) and dashboard |
| `config/` | Run scripts |
| `tests/` | Host unit tests (frame parser, firewall policy, contract, evidence, STM32 guard parser) |
| `docs/` | Build logs per stage, Pi GPIO notes, STM32 update notes |

## Limitations
- Evidence uses a built-in demo HMAC key unless `otg.key` is provided.
- `src/otaguard` and `src/hmi` are placeholders; in the demo, OTA images are sent to the STM32 with `ota_send.py` and the trial is shown on the web dashboard.
- On the Pi, the trial window and thresholds are fixed values tuned for the demo firmware.

## License
See [LICENSE](LICENSE).
