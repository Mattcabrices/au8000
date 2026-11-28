#!/bin/sh
# Read-only extraction of the two 64K sign.bin partitions for local analysis.
set -u
for p in 9 10; do
  echo "== mmcblk0p$p base64 (65536 bytes) =="
  dd if="/dev/mmcblk0p$p" bs=65536 count=1 2>/dev/null | base64
done
true
