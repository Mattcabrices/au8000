#!/bin/sh
# Read-only hardware/software inventory for the platform-port assignment.
# No service, display, input-grab, audio-playback or boot changes.
set -u
echo '== identity =='
uname -a
cat /proc/cmdline
echo '== fdt availability =='
ls -l /sys/firmware/fdt 2>&1
ls -ld /proc/device-tree 2>&1
command -v dtc fdtdump 2>&1
cat /proc/device-tree/model 2>/dev/null; echo
tr '\0' ' ' < /proc/device-tree/compatible 2>/dev/null; echo
for p in /proc/device-tree/chosen/bootargs /proc/device-tree/chosen/bootloader-version /proc/device-tree/chosen/version; do
  printf '%s: ' "$p"; tr '\0' ' ' < "$p" 2>/dev/null; echo
done
echo '== kernel modules (relevant) =='
grep -E '^(mt7668|mali|sdp|nikel|tztv|sfd|smack|snd)' /proc/modules 2>/dev/null | head -40
cat /sys/module/mt7668/version 2>&1 | head -1
echo '== ALSA =='
cat /proc/asound/cards 2>&1
cat /proc/asound/devices 2>&1 | head -30
ls -l /dev/snd 2>&1 | head -30
command -v amixer alsactl aplay speaker-test 2>&1
echo '== input / rc-core =='
cat /proc/bus/input/devices 2>&1 | head -80
ls -l /sys/class/rc 2>&1
for d in /sys/class/rc/rc*; do
  [ -e "$d" ] || continue
  printf '%s name=' "$d"; cat "$d/name" 2>/dev/null
  printf '%s protocols=' "$d"; cat "$d/protocols" 2>/dev/null
done
ls -l /dev/input 2>&1 | head -30
ls -l /dev/lirc* 2>&1
echo '== wifi =='
ls /lib/firmware 2>&1 | head -40
ls -l /lib/firmware/mtk 2>&1 | head -20
cat /sys/module/mt7668/version 2>&1 | head -1
cat /proc/net/wireless 2>&1
echo '== running services snapshot =='
systemctl list-units --type=service --state=running --no-pager 2>&1 | head -45
echo '== top processes by RSS =='
ps -eo pid,ppid,rss,comm --sort=-rss 2>&1 | head -25
echo '== partitions and mounts =='
cat /proc/partitions 2>&1 | head -20
mount 2>&1 | grep -E ' / | /opt | /tmp | /dev | /run ' | head -15
true
