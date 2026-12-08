# Day 3 - contractd (rules + ML), two new fault cases

New: `src/contractd/{main.c,contract.c,contract.h}`, `tests/contract_test.c`.
Changed: `firewall` (observer queue for contractd), `verdictd` (asks contractd, early reject),
`tbmsim` (v4, v5), `proto.h` (frame_t.phase, in-memory only), `ipc.h`, `config/run_day2.sh`, `Makefile`.

Why: a candidate can break the receiver WITHOUT crashing the shadow. contractd judges raw traffic,
independently of librx.

- Rules R1-R8: heartbeat cadence, command completeness, command period, value bounds, target-speed
  step (<= 40 rpm), reserved bytes zero, firmware identity stable, known ids and field ranges.
- ML: online Gaussian model of normal traffic (per 1 s window: heartbeat / conn-status / command / total
  frame rates, heartbeat max gap, speed-field volatility), learned from the validated version.
  Window is anomalous at > 6 sigma; candidate fails if >= 2 windows and >= 30 % are anomalous.

Scenarios (`sh run_day2.sh <name>`):
| name   | candidate | what it does                                   | who catches it           |
|--------|-----------|------------------------------------------------|--------------------------|
| reject | v2        | drops command frame 2 -> librx NULL deref      | shadow SIGSEGV (+ rule R2) |
| accept | v3        | good update                                    | passes, goes live        |
| sneaky | v4        | 120 rpm target, accel 500, no crash            | contract rules R4/R5     |
| drift  | v5        | all values legal, conn-status 10x rate         | ML anomaly model         |
