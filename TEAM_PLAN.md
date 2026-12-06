# Team Plan — Receiver-Side Pre-Activation OTA Validation on QNX 8.0

**Team ICONIC · CIT Chennai · QNX Global Hackathon 2026 (Automotive & Mobility)**

> **Official deadline: Dec 16, 12:30 am IST** — but the team travels from **Dec 14**.
> **Our deadline: submit by Dec 13, 9:00 pm IST.** Everything below is planned to that date.
> **Pi 5 must be in hand by Dec 11** for bring-up on Dec 12.

Full technical detail: see `docs/` (Technical Report v2). This file is the who / what / when.

---

## 1. Who owns what

| Person | Owns | Folders |
|---|---|---|
| **Tillai** | **A** — QNX core + Pi bring-up · **C** — AI contract, evidence, OEM server | `src/librx` `src/uart_gw` `src/drivectl` `src/step_rm` `src/firewall` `src/shadow` `src/verdictd` `src/contractd` `src/evidence` `server/` `config/ham*` |
| **Srikanth** | **B** — STM32 firmware + bootloader · **D-code** — status, HMI, policy, traces, testing | `stm32/` `src/otaguard` `src/hmi` `config/secpol*` `traces/` `docs/test-log.md` |
| **Nuha + Saru** | **D-docs** — README, Devpost, diagrams, video | `README.md` `docs/` (diagrams, video script) |

Tillai reviews all merges to `main`.

---

## 2. Work packages

### A · QNX core — Tillai
- [ ] `librx` — frame parsing, 0x1A2 multi-frame reassembly (latent "all frames arrive" assumption that v2 breaks)
- [ ] `uart_gw` — serial → validated frames (SOF/EOF, CRC-16), timestamps, forwards to firewall
- [ ] `drivectl` — 5 ms loop, core 0 runmask, SCHED_FIFO 60, devctl to `/dev/step0`
- [ ] `step_rm` — resource manager `/dev/step0`; SIM back-end (VM) + GPIO back-end (Pi); step thread FIFO 62; 50 ms watchdog; jitter stats
- [ ] `firewall` — NORMAL / TRIAL / ACTIVE_NEW, safe defaults, contract checks
- [ ] `shadow` — trial chamber, SCHED_SPORADIC, cores 1–3, no access to `/dev/step0`
- [ ] `verdictd` — update state machine, ACCEPT / REJECT, GUARD_CMD 0x7E0 to STM32
- [ ] HAM config (watch drivectl, shadow, firewall, verdictd)
- [ ] `MONOLITHIC=1` baseline (librx inside drivectl, no guard) — must reproduce the crash
- [ ] Pi 5 bring-up: flash image, `TARGET=aarch64le SIM=0`, real GPIO step_rm, final timing

### B · STM32 telematics module (Nucleo-F410RB) — Srikanth
- [ ] Firmware **v1**: 0x100 heartbeat (100 ms), 0x1B0 status (200 ms), 0x1A2 4-frame command (2 s), 0x1F0 update status
- [ ] Firmware **v2**: same, but drops a middle frame of 0x1A2 intermittently
- [ ] Fault variants **v2a–v2f**: missing frame · rate burst · out-of-range value · wrong sequence · stuck/silent · malformed length
- [ ] Firmware **v3**: good update (new status field, all frames complete)
- [ ] **Bootloader** (sector 0): slot A = sectors 1–3, slot B = sector 4; states NEW / PENDING / VALID / INVALID; VTOR jump; auto-revert after 2 uncommitted boots
- [ ] App: receive image over USART2 (ST-LINK USB) → write inactive slot → CRC-32 → mark NEW
- [ ] App: ACCEPT (0x7E0) → mark VALID · ROLLBACK → mark INVALID + reset
- Frame format: `src/common/proto.h` (do not change without telling Tillai)

### C · AI contract, evidence, OEM server — Tillai
- [ ] `contractd` (C) — loads learned contract, scores live traffic, outputs anomaly score + reasons
- [ ] Model (Python, laptop) — learns per-ID rate, jitter, completeness, ranges from v1 logs; trains Isolation Forest / autoencoder; exports contract JSON
- [ ] `evidence` (C) — SHA-256 hash chain + Ed25519 signatures (OpenSSL 3 on QNX); JSON + PDF decision report
- [ ] Server (Python, FastAPI) — hosts images, pushes v2/v3 to Nucleo over serial, receives + verifies signed verdict, halts campaign on REJECT
- [ ] Fleet dashboard (web) — car-1 real + simulated car-2…N, campaign state, record chain viewer

### D-code · Status, HMI, policy, proof — Srikanth
- [ ] `otaguard` — resource manager `/dev/otaguard` (`cat /dev/otaguard` → live state, timing, verdict)
- [ ] `hmi` — text console dashboard first → graphical (QNX Screen)
- [ ] Security policy — shadow denied `/dev/step0`, GPIO, serial, spawn; only drivectl → step_rm
- [ ] tracelogger captures (`.kev`) idle vs during trial; System Profiler screenshots
- [ ] Test log `docs/test-log.md` — every scenario (v1, v2, v2a–f, v3, baseline vs guarded) with results
- [ ] Metrics table — drive interruptions, step jitter, time-to-verdict, rollback time, false rejects

### D-docs · README, Devpost, video — Nuha + Saru
- [ ] README — what it does, hardware, build/run steps (QNX version, target, toolchain), **QNX features used → file + function names** (required by judges)
- [ ] Devpost write-up — problem, solution, how it works, QNX usage, challenges, what's next
- [ ] Diagrams for README/video (from report)
- [ ] Video script + storyboard (**under 3 minutes**)
- [ ] Record screens + hardware shots, edit, upload to YouTube (public/unlisted), link on Devpost
- [ ] Final proofread of everything

---

## 3. Build order (tiers)

| Tier | Dates | Content | Rule |
|---|---|---|---|
| **1 — Core** | Dec 7–9 | librx, uart_gw, drivectl, step_rm (SIM), firewall, shadow, verdictd, HAM, MONOLITHIC baseline · STM32 v1/v2/v3 + bootloader | Demo-able by Dec 9 night |
| **2 — Depth** | Dec 10–11 | contractd + ML model, evidence + PDF, FastAPI server + dashboard, v2a–f, security policy, tracelogger proof, otaguard, hmi | Layered on working core |
| **3 — Finish** | Dec 12–13 | Graphical HMI, Pi bring-up + NEMA17, final metrics, video, Devpost | **Submit Dec 13, 9 pm** |

---

## 4. Day plan

| Date | Tillai | Srikanth | Nuha + Saru |
|---|---|---|---|
| **Dec 7** | QNX VM up · librx, uart_gw, drivectl, step_rm (SIM) | STM32 v1: frames out on USB serial · start v2 | Read report · README skeleton |
| **Dec 8** | firewall · MONOLITHIC baseline crash · **integration 1** | v2 + variants a–f · **integration 1** · bootloader slots | README + Devpost draft |
| **Dec 9** | shadow · verdictd · HAM | Bootloader: image receive (USART2), PENDING/VALID/INVALID, ACCEPT/ROLLBACK | Video script + storyboard |
| **Dec 10** | **Integration 2** · contractd + model | **Integration 2** · otaguard · security policy | Diagrams for README/video |
| **Dec 11** | evidence + PDF · server + dashboard · **integration 3** | hmi (text → graphical) · tracelogger captures · test log | Record VM/dashboard screen footage |
| **Dec 12** | **Pi bring-up** · real step_rm · NEMA17 · final timing | A4988/NEMA17 wiring · metrics on Pi · full test run | Record hardware shots |
| **Dec 13** | Final fixes · README QNX-feature list · **submit by 9 pm** | Final test run · screenshots | Edit video (<3 min) · YouTube upload · Devpost proofread |

Work days are long this week. Integration happens the same day modules finish — no waiting.

---

## 5. Integration points

| # | Date | What must work |
|---|---|---|
| 1 | Dec 8 | STM32 v1 frames → `uart_gw` → `drivectl` running on real data (VM) · MONOLITHIC v2 crash reproduced |
| 2 | Dec 10 | STM32 v2 → shadow crashes → verdictd REJECT → STM32 rolls back → wheel (SIM) never stops · v3 accepted |
| 3 | Dec 11 | Server pushes update → verdict signed → campaign halted · contractd score + reasons in evidence · otaguard/hmi show it |
| 4 | Dec 12 | Everything on Pi 5 + NEMA17 |
| — | Dec 13 | Submitted |

---

## 6. Hardware

| Part | Role | Status |
|---|---|---|
| Raspberry Pi 5 + 27 W PSU | Drive controller + guard (QNX 8.0) | **Must arrive by Dec 11** |
| 32 GB microSD | QNX image (`rpi5.img`, 12.5 GB) | Buy |
| STM32 Nucleo-F410RB | Telematics module | Have |
| NEMA17 + A4988 + heatsink | Drive wheel | Have |
| 12 V 2 A supply + 100 µF cap | Motor power | Buy cap / check supply |
| Breadboard + jumpers, wheel/coupler | Wiring, visibility | Buy |

**Pi 5 pins:** 8 TXD0 → Nucleo PA10 · 10 RXD0 ← Nucleo PA9 · 11 GPIO17 → STEP · 13 GPIO27 → DIR · 15 GPIO22 → EN · 1 3V3 → A4988 VDD · 6/14 GND common.
**A4988:** RESET↔SLEEP bridged · MS1, MS2 → 3.3 V, MS3 → GND (1/8 step) · 100 µF across VMOT–GND · current limit ≈ 1 A.

---

## 7. How we work

- **Branches:** `tillai/<module>`, `srikanth/<module>`, `docs/<topic>` → pull request → Tillai merges to `main`.
- **Commits:** small, clear messages (`step_rm: add 50 ms watchdog`).
- **Never commit:** licence keys, private keys (`*.pem`, `*.key`), build outputs (`bin/`).
- **Build (Windows):** use **cmd**, not PowerShell:
  ```
  C:\qnx800\qnxsdp-env.bat
  make                          # QNX VM, simulated actuator
  make MONOLITHIC=1             # baseline
  make TARGET=aarch64le SIM=0   # Raspberry Pi 5
  ```
- **QNX install gotcha:** Windows username with a space → run installer with `-data C:\qnxws` and install SDP to `C:\qnx800`.
- **Daily check-in (10 pm):** what's done, what's blocked, tomorrow's task. Update the checkboxes in this file.

---

## 8. Submission checklist (Devpost)

- [ ] Public repo, Apache-2.0 licence
- [ ] README: build/run steps with QNX 8.0 version, target (Pi 5 / x86_64 VM), toolchain (`qcc`)
- [ ] README: QNX features used, with file and function names
- [ ] YouTube video under 3 minutes, link added
- [ ] Devpost project: category Automotive & Mobility, all 4 members joined
- [ ] Screenshots: traces, otaguard, HMI, dashboard, hardware
- [ ] Submitted by **Dec 13, 9:00 pm IST** (official cut-off Dec 16, 12:30 am IST)
