#!/bin/sh
# Sequential reversible trials; restore each unit before trying the next.
set -u
for UNIT in media-analytics-service.service kpi-logging.service contents-recognition-service.service; do
echo '== Preconditions =='
active=$(systemctl is-active "$UNIT")
echo "original state: $active"
[ "$active" = active ] || { echo "Skipping inactive $UNIT"; continue; }
required=$(systemctl show "$UNIT" -p RequiredBy)
echo "$required"
[ "$required" = RequiredBy= ] || { echo "Skipping required $UNIT"; continue; }
systemctl show "$UNIT" -p MainPID -p Restart -p WantedBy
pid=$(systemctl show "$UNIT" -p MainPID | cut -d= -f2)
if [ -r "/proc/$pid/status" ]; then grep -E '^(Name|VmRSS|VmSize):' "/proc/$pid/status"; fi
echo '== Baseline memory =='
grep -E '^(MemAvailable|MemFree|SwapFree):' /proc/meminfo
# Install the cleanup trap before making the reversible change.
restore() {
    systemctl start --no-block "$UNIT"
    echo 'restore requested'
}
trap restore EXIT
trap 'exit 130' INT TERM
systemctl stop --no-block "$UNIT" || exit 4
sleep 4
echo '== Stopped state =='
systemctl is-active "$UNIT" || true
systemctl show "$UNIT" -p MainPID -p SubState
sleep 16
echo '== Memory after 20 seconds =='
grep -E '^(MemAvailable|MemFree|SwapFree):' /proc/meminfo
echo '== Core service health =='
for core in connman.service pulseaudio.service source-service.service sdbd.service sampwn.service; do
    echo "$core: $(systemctl is-active "$core")"
done
ps -eo pid,comm | grep -E 'enlightenment|tv-viewer'
# Restore now and verify, rather than leaving cleanup to the next reboot.
restore
trap - EXIT INT TERM
sleep 4
echo '== Restored state =='
systemctl is-active "$UNIT"
systemctl show "$UNIT" -p MainPID
done
