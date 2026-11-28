#!/bin/sh
# Second read-only probe: memory devices, audio controls, firmware hashes,
# partitions, input consumers and boot/recovery files.
set -u
echo '== memory devices =='
ls -l /dev/sdp_mem /dev/sdp_mmap /dev/mem /dev/kmem 2>&1
echo '== kernel config availability =='
ls -l /proc/config.gz /boot/config-* 2>&1 | head -5
echo '== partitions =='
cat /proc/partitions 2>&1 | grep -E 'mmcblk|mtd' | head -30
ls -l /dev/mmcblk0p* 2>&1 | head -30
echo '== input/lirc consumers =='
ls -l /proc/*/fd 2>/dev/null | grep -E '/dev/input/event|/dev/lirc' | sed 's/.*-> //' | sort | uniq -c | head -30
echo '== audio controls =='
for c in 0 1 2; do echo "--- card $c"; amixer -c $c scontrols 2>&1 | head -25; done
echo '== firmware hashes =='
sha256sum /lib/firmware/mtk/WIFI_RAM_CODE_MT7668.bin /lib/firmware/mtk/WIFI_RAM_CODE2_USB_MT7668.bin 2>&1
ls -l /lib/firmware/sdp_mfc 2>&1 | head -10
ls -l /lib/modules/linux/kernel/soc/ 2>&1 | head -20
echo '== chosen / boot files =='
ls -l /proc/device-tree/chosen 2>&1
for f in /proc/device-tree/chosen/*; do printf '%s: ' "$f"; tr -d '\0' < "$f" 2>/dev/null | head -c 300; echo; done
echo '== dmesg driver/firmware lines =='
dmesg 2>/dev/null | grep -iE 'sdp_drm|sdp_alsa|mt7668|mcirb|wt61|firmware|sdp_mem' | head -40
true
