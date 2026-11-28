#!/bin/sh
# Read-only probe of the live tztv_bootmode module/sysfs interface.
set -u
echo "== modinfo =="
modinfo tztv_bootmode 2>&1 | head -40
echo "== module parameters =="
ls -l /sys/module/tztv_bootmode/parameters 2>/dev/null
for f in /sys/module/tztv_bootmode/parameters/*; do
  [ -e "$f" ] && echo "$f: $(cat "$f" 2>/dev/null)"
done
echo "== platform driver =="
ls -l /sys/bus/platform/drivers 2>/dev/null | grep -i bootmode
find /sys/bus/platform/drivers -maxdepth 2 -iname '*bootmode*' 2>/dev/null | head -20
echo "== sysfs device matches =="
find /sys/devices -maxdepth 6 -iname '*bootmode*' 2>/dev/null | head -20
echo "== /dev and /proc/misc =="
ls -l /dev/*boot* 2>/dev/null
grep -i bootmode /proc/misc 2>/dev/null
echo "== dmesg bootmode lines =="
dmesg 2>/dev/null | grep -i 'bootmode\|boot mode\|boot-mode' | head -30
echo "== device-tree node properties =="
ls -l /proc/device-tree/tztv_bootmode@B 2>/dev/null
for f in /proc/device-tree/tztv_bootmode@B/*; do
  [ -e "$f" ] && echo "$f: $(tr -d '\0' < "$f" 2>/dev/null | head -c 200)"
done
true
