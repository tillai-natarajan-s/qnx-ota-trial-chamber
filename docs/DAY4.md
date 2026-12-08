# Day 4 - evidence uplink, OEM server, dashboard

Vehicle (QNX): `src/evidence/{main.c,record.c,record.h}`, `src/common/sha256.[ch]`; `verdictd` and `uart_gw`
report lifecycle events; `uart_gw` accepts a release command (MT_GW_UPDATE). `evidence` is the only
process with network access.
Server: `server/app.py`, `store.py`, `simvehicle.py`, `static/`.
Tests: `make hosttest` (adds record_test: bundle built in C, SHA-256 + HMAC verified in Python).

Run: start the server on Windows (server/README.md), then on the VM `sh run_day4.sh live`,
then Releases -> Release to vehicle.
