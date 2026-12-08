#!/bin/sh
# run_baseline.sh - TODAY'S VEHICLE: no trial chamber, no guard.
# The same v2 firmware reaches the drive controller directly.
#   sh run_baseline.sh            OTA to faulty v2 at t=12 s
#   sh run_baseline.sh good       OTA to good v3 at t=12 s (control run)
# Needs the binaries from  make baseline  (bin/x86_64-mono) in the current folder.
V=2
[ "$1" = "good" ] && V=3
slay -f step_rm firewall drivectl uart_gw verdictd shadow contractd evidence 2>/dev/null
sleep 1
./step_rm &
sleep 1
./firewall &
sleep 1
./drivectl -q &
sleep 1
./uart_gw -g 1 -u $V:12 &
echo "BASELINE (no guard): OTA to v$V at t=12 s"
dead=0
t=0
while true; do
  sleep 1
  t=$((t+1))
  if pidin -p drivectl 2>/dev/null | grep -q drivectl; then
    echo "t=${t}s  DRIVE CONTROLLER: alive"
  elif [ $dead -eq 0 ]; then
    dead=1
    echo "t=${t}s  *** DRIVE CONTROLLER DEAD - candidate firmware crashed it, wheel dropped to safe hold ***"
  else
    echo "t=${t}s  DRIVE CONTROLLER: dead"
  fi
done
