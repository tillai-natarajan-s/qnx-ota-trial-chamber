# Day 2 - trial chamber, verdict, guard

New / changed: `src/common/fwpolicy.[ch]`, `src/common/ipc.h`, `src/firewall`, `src/shadow`,
`src/verdictd`, `src/uart_gw` (-u, guard channel), `src/drivectl` (status), `config/run_day2.sh`,
`tests/fwpolicy_test.c`.

Build (cmd, after `C:\qnx800\qnxsdp-env.bat`):  `make`        host tests: `make hosttest`

Run on the QNX VM (as root, binaries + run_day2.sh in one folder):

    sh run_day2.sh reject     # OTA to faulty v2 at t=12 s
    sh run_day2.sh accept     # OTA to good v3 at t=12 s

Expected `reject`: wheel stays 60 rpm; drivectl never dies; firewall logs
"NEW FIRMWARE -> TRIAL"; shadow dies SIGSEGV; verdictd logs VERDICT REJECT;
uart_gw logs ROLLBACK; verdicts.jsonl has one REJECT line.
Expected `accept`: trial runs 8 s, VERDICT ACCEPT, firewall ACTIVE_NEW then NORMAL, v3 drives the wheel.
Baseline for comparison: Day-1 build `make MONOLITHIC=1` + `run_day1.sh 2` -> drivectl dies.
