#!/bin/sh
# Read-only eMMC layout probe for native-boot research.
# Lists partitions, device nodes and the MBR/GPT header. No writes, no mounts.
set -u
echo "== uname =="
uname -a
echo "== partitions =="
cat /proc/partitions
echo "== mmc device nodes =="
ls -l /dev/mmcblk0 /dev/mmcblk0p* /dev/mmcblk0boot* /dev/mmcblk0rpmb 2>/dev/null
echo "== by-name/by-partlabel =="
ls -l /dev/disk/by-name /dev/disk/by-partlabel /dev/block/by-name 2>/dev/null
echo "== tools =="
for c in fdisk sfdisk gdisk parted hexdump od dd; do
  p=$(command -v "$c" 2>/dev/null) && echo "$c=$p"
done
echo "== fdisk -l =="
fdisk -l /dev/mmcblk0 2>&1 | head -80
echo "== sfdisk -d =="
sfdisk -d /dev/mmcblk0 2>&1 | head -80
echo "== mbr/gpt header (LBA0-1) =="
dd if=/dev/mmcblk0 bs=512 count=2 2>/dev/null | hexdump -C | head -40
echo "== boot0/boot1 size and first sector =="
for d in /dev/mmcblk0boot0 /dev/mmcblk0boot1; do
  if [ -e "$d" ]; then
    echo "$d"
    dd if="$d" bs=512 count=1 2>/dev/null | hexdump -C | head -8
  fi
done
true
