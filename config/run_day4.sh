#!/bin/sh
# run_day4.sh - full guarded chain + evidence uplink to the OEM server
#   sh run_day4.sh live   [server]   releases come from the dashboard (Releases -> Release to vehicle)
#   sh run_day4.sh reject [server]   automatic OTA to v2 at t=12 s   (also: accept, sneaky, drift)
# server defaults to 192.168.56.1:8000 (the Windows host as seen from the VirtualBox host-only network)
# Run as root. All binaries + this script in the current folder.
SCEN=${1:-live}
SRV=${2:-192.168.56.1:8000}
ALL="step_rm firewall drivectl uart_gw verdictd shadow contractd evidence"
slay -f $ALL 2>/dev/null
rm -f verdicts.jsonl
sleep 1
./step_rm &
sleep 1
./firewall &
sleep 1
./drivectl -q &
./contractd &
sleep 1
./verdictd -t 8000 -n 3 -s ./shadow -o verdicts.jsonl &
./evidence -s "$SRV" -i QNX-VM-01 -k otg.key -d bundles &
sleep 1
case "$SCEN" in
  live)   ./uart_gw -g 1 & ;;
  reject) ./uart_gw -g 1 -u 2:12 & ;;
  accept) ./uart_gw -g 1 -u 3:12 & ;;
  sneaky) ./uart_gw -g 1 -u 4:12 & ;;
  drift)  ./uart_gw -g 1 -u 5:12 & ;;
  *) echo "usage: sh run_day4.sh live|reject|accept|sneaky|drift [server_ip:port]"; exit 1 ;;
esac
echo "running ($SCEN), uplink to $SRV - open http://<server>:8000 . Stop: Ctrl-C then slay -f $ALL"
wait
