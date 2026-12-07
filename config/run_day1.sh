#!/bin/sh
# run_day1.sh - start the Day-1 chain on the QNX target (VM or Pi)
#   sh run_day1.sh 1            software sender v1 (good)
#   sh run_day1.sh 2            software sender v2 (drops frame 2 -> drivectl crashes in MONOLITHIC)
#   sh run_day1.sh /dev/ser2    real STM32 on serial port
# Run as root (sub-ms timer resolution + FIFO priorities). Binaries in current dir.
SRC=${1:-1}
slay -f step_rm firewall drivectl uart_gw 2>/dev/null
sleep 1
./step_rm &
sleep 1
./firewall &
sleep 1
./drivectl &
sleep 1
case "$SRC" in
  /dev/*) ./uart_gw -d "$SRC" & ;;
  *)      ./uart_gw -g "$SRC" & ;;
esac
echo "running - 'cat /dev/step0' for wheel status, 'pidin -p drivectl' to check drivectl, Ctrl-C then 'slay step_rm firewall drivectl uart_gw' to stop"
wait
