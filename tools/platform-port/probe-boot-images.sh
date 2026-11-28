#!/bin/sh
# Read-only boot-image header/hash probe. No writes, no mounts, no boot.
set -u
for p in 5 6; do
  echo "== mmcblk0p$p uImage header (64 bytes) =="
  dd if="/dev/mmcblk0p$p" bs=64 count=1 2>/dev/null | hexdump -C
done
for p in 7 8; do
  echo "== mmcblk0p$p dtb header (64 bytes) =="
  dd if="/dev/mmcblk0p$p" bs=64 count=1 2>/dev/null | hexdump -C
done
for p in 9 10; do
  echo "== mmcblk0p$p sign header (64 bytes) =="
  dd if="/dev/mmcblk0p$p" bs=64 count=1 2>/dev/null | hexdump -C
done
echo "== sha256 of kernel/dtb slots =="
for p in 5 6 7 8; do
  sha256sum "/dev/mmcblk0p$p" 2>&1
done
true
