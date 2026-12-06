# Receiver-Side Pre-Activation OTA Validation on QNX 8.0

An OS-enforced trial chamber on QNX 8.0 that lets a safety-critical vehicle controller veto a peer module's OTA update before it goes live, protecting the first car.

**Team ICONIC — CIT Chennai** · QNX Global Hackathon 2026 · Automotive & Mobility

## Hardware
Raspberry Pi 5 (QNX 8.0) · STM32 Nucleo-F410RB (telematics module) · A4988 + NEMA17 (drive wheel)

## Build
Requirements: QNX SDP 8.0. On Windows use **cmd** (not PowerShell):

```
C:\qnx800\qnxsdp-env.bat
make                           # x86_64 QNX VM, simulated actuator
make TARGET=aarch64le SIM=0    # Raspberry Pi 5
make MONOLITHIC=1              # baseline (no guard) for comparison
```

## Repository layout
| Path | Contents |
|---|---|
| `src/common` | Shared frame format and message types |
| `src/librx` | Receiver library (linked into drivectl and shadow) |
| `src/drivectl` | Drive controller, core 0, SCHED_FIFO |
| `src/step_rm` | Stepper resource manager `/dev/step0` |
| `src/uart_gw` | Serial gateway |
| `src/firewall` | Frame firewall, NORMAL / TRIAL / ACTIVE_NEW |
| `src/shadow` | Trial chamber (isolated, SCHED_SPORADIC) |
| `src/contractd` | AI interaction contract |
| `src/verdictd` | Trial manager, ACCEPT / REJECT |
| `src/otaguard` | Status resource manager `/dev/otaguard` |
| `src/evidence` | Signed hash-chained decision log |
| `src/hmi` | Driver display |
| `stm32` | Bootloader + telematics firmware v1 / v2 / v3 |
| `server` | OEM OTA server and fleet dashboard |
| `config` | Security policy, HAM, contract, startup |
| `traces` | Kernel traces (.kev) |
| `docs` | Report and diagrams |

## License
Apache-2.0
