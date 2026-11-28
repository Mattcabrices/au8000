#!/bin/sh
# Read-only boot-chain capability probe: kexec presence, boot0 strings, early blobs.
set -u
echo "== kexec symbols =="
grep -i kexec /proc/kallsyms 2>/dev/null | head -15
echo "== kexec sysfs/sysctl =="
ls -l /sys/kernel 2>/dev/null | grep -i kexec
cat /proc/sys/kernel/kexec_load_disabled 2>/dev/null
echo "== boot0 strings (first 64K) =="
dd if=/dev/mmcblk0boot0 bs=4096 count=16 2>/dev/null | strings | head -50
echo "== p1/p2 ddr.init headers =="
for p in 1 2; do
  echo "p$p:"
  dd if="/dev/mmcblk0p$p" bs=64 count=1 2>/dev/null | hexdump -C
done
echo "== p3/p4 seret headers =="
for p in 3 4; do
  echo "p$p:"
  dd if="/dev/mmcblk0p$p" bs=64 count=1 2>/dev/null | hexdump -C
done
true
