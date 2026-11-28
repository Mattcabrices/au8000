#!/bin/sh
# Read-only audio policy, ALSA control status and per-unit RSS snapshot.
# No sound playback, no service changes, no control writes.
set -u
echo '== process label =='
cat /proc/self/attr/current 2>&1
echo '== audio smack policy files =='
ls -l /etc/smack_device/ 2>&1 | head -20
cat /etc/smack_device/sdp-audio-control.list 2>&1 | head -40
echo '== control device labels =='
ls -l /dev/snd/controlC0 /dev/snd/controlC1 /dev/snd/controlC2 2>&1
command -v getfattr 2>&1
getfattr -n security.SMACK64 /dev/snd/controlC0 2>&1 | head -5
echo '== alsactl info =='
alsactl info 2>&1 | head -25
echo '== per-unit RSS =='
systemctl list-units --type=service --state=running --no-legend --no-pager 2>/dev/null | awk '{print $1}' | while read u; do
  pid=$(systemctl show -p MainPID --value "$u" 2>/dev/null)
  [ -n "$pid" ] && [ "$pid" != "0" ] || continue
  rss=$(awk '/VmRSS/{print $2}' "/proc/$pid/status" 2>/dev/null)
  [ -n "$rss" ] && echo "$rss $u $pid"
done | sort -rn | head -40
echo '== candidate unit dependencies =='
for u in adagent-service.service kpi-logging.service contents-recognition-service.service media-analytics-service.service canalysis-service.service connman-logger.service; do
  echo "--- $u"
  systemctl show -p RequiredBy -p WantedBy -p Restart -p MainPID "$u" 2>&1 | head -6
done
true
