# Day 1 — build and run

## What exists now
| Module | State |
|---|---|
| `src/common/proto.h` | **Frozen wire format + payload fields** (Srikanth: implement exactly this) |
| `src/common/frame.c` | Encoder / streaming decoder, CRC-16/CCITT-FALSE |
| `src/common/tbmsim.c` | Software telematics sender v1 / v2 / v3 (test without the Nucleo) |
| `src/librx` | Receiver library **with the deliberate latent defect** (missing frame 2 → NULL deref) |
| `src/uart_gw` | Serial or software source → validated frames → firewall |
| `src/firewall` | Day-1: NORMAL pass-through queue (guard modes come Day 2–3) |
| `src/drivectl` | Core 0, FIFO 60, 5 ms timer-pulse loop, librx, devctl to `/dev/step0` |
| `src/step_rm` | Resource manager `/dev/step0`, step thread FIFO 62, 50 ms watchdog, jitter stats, SIM back-end |

## 1. Host self-test (any PC with gcc)
```
make hosttest
```
Expected: CRC KAT OK · v1 30 cmds · v3 30 cmds · **v2 killed by SIGSEGV** · HOST TEST PASSED

## 2. Build for the QNX VM (Windows cmd)
```
C:\qnx800\qnxsdp-env.bat
make clean && make                 # guarded build (Day-1 = pass-through)
make clean && make MONOLITHIC=1    # baseline build
```

## 3. Copy to the VM and run (as root)
Copy `bin/x86_64/*` and `config/run_day1.sh` to the VM (QNX Toolkit "Copy to target" or `scp`), then:
```
chmod +x step_rm firewall drivectl uart_gw
sh run_day1.sh 1        # v1: wheel turns, cmds increase every 2 s
cat /dev/step0          # wheel status: rpm, steps, jitter, gaps
sh run_day1.sh 2        # v2: drivectl dies on 3rd command -> step_rm WATCHDOG -> safe hold speed
```

## 4. Expected output
- `[drivectl] ... TBM v1.0 slot A | cmds=N target=60 rpm profile=normal`
- `[step_rm]  60.0 rpm  1600 sps ... jitter max=.. us`
- With v2: `drivectl` disappears (`Memory fault`), then `[step_rm] WATCHDOG: no command for >50 ms -> safe state`

That v2 crash **is the Jeep 25V710 failure reproduced on QNX**. Day 2–3 adds the trial chamber so it never reaches drivectl.

## 5. Real STM32
When Srikanth's v1 firmware sends frames on the Nucleo USB port and the COM port is passed into the VM:
```
sh run_day1.sh /dev/ser2
```
Add `-v` to `uart_gw` in the script to print every frame.
