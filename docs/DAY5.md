# Day 5 - baseline for the side-by-side demo

Same faulty v2 firmware, two vehicles:

| | Baseline (today) | Guarded (this project) |
|---|---|---|
| Binaries | `make baseline` -> bin/x86_64-mono | `make` -> bin/x86_64 |
| Script | `run_baseline.sh` | `run_day4.sh live` / `reject` |
| v2 reaches | drive controller directly | shadow chamber only |
| Result | drivectl SIGSEGV, wheel loses its command, step_rm watchdog drops to safe hold | shadow dies, REJECT, wheel stays at 60 rpm |

## Build (Windows cmd)
```
C:\qnx800\qnxsdp-env.bat
make baseline
scp -i C:/qnxvm/qnxkey -o Ciphers=aes256-ctr -o MACs=hmac-sha2-256 -r bin/x86_64-mono root@192.168.56.101:/data/home/root/d1/
scp -i C:/qnxvm/qnxkey -o Ciphers=aes256-ctr -o MACs=hmac-sha2-256 config/run_baseline.sh root@192.168.56.101:/data/home/root/d1/
```
## Run (VM)
```
cd /data/home/root/d1
slay -f step_rm firewall drivectl uart_gw verdictd shadow contractd evidence
cp x86_64-mono/* .
tr -d '\r' < run_baseline.sh > rb.sh
sh rb.sh
```
Expect: `alive` for 12 s, then `*** DRIVE CONTROLLER DEAD ***`, step_rm prints WATCHDOG.
Control run: `sh rb.sh good` -> v3 passes, drivectl stays alive.
After the baseline, **restore the guarded binaries**: `cp x86_64/* .` then `sh r4.sh live`.
