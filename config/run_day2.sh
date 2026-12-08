#!/bin/sh
# run_day2.sh - full guarded chain on the QNX target (VM or Pi)
#   sh run_day2.sh reject     v1 running, OTA to faulty v2 at t=12 s  -> shadow chamber crashes, rejected
#   sh run_day2.sh accept     v1 running, OTA to good v3 at t=12 s    -> trial passes, v3 goes live
#   sh run_day2.sh sneaky     OTA to v4: no crash, but 120 rpm + huge accel -> contract rules reject it
#   sh run_day2.sh drift      OTA to v5: no crash, no rule broken, traffic pattern abnormal -> ML rejects it
#   sh run_day2.sh /dev/ser2  real STM32 on that serial port
# Run as root. Binaries (step_rm firewall drivectl uart_gw verdictd shadow) in current dir.
# Watch:  cat /dev/step0     tail -f verdicts.jsonl
SCEN=${1:-reject}
slay -f step_rm firewall drivectl uart_gw verdictd shadow contractd 2>/dev/null
rm -f verdicts.jsonl
sleep 1
./step_rm &
sleep 1
./firewall &
sleep 1
./drivectl &
sleep 1
./contractd -v &
sleep 1
./verdictd -t 8000 -n 3 -s ./shadow -o verdicts.jsonl &
sleep 1
case "$SCEN" in
  reject) ./uart_gw -g 1 -u 2:12 & ;;
  accept) ./uart_gw -g 1 -u 3:12 & ;;
  sneaky) ./uart_gw -g 1 -u 4:12 & ;;
  drift)  ./uart_gw -g 1 -u 5:12 & ;;
  /dev/*) ./uart_gw -d "$SCEN" & ;;
  *) echo "usage: sh run_day2.sh reject|accept|sneaky|drift|/dev/serN"; exit 1 ;;
esac
echo "running ($SCEN) - Ctrl-C then: slay -f step_rm firewall drivectl uart_gw verdictd shadow contractd"
wait
