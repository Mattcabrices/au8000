#!/bin/sh
# Read-only boot-entry/update mechanism probe. No writes, no update commands.
set -u
echo "== cmdline =="
cat /proc/cmdline
echo "== gpt partition entries base64 (LBA2..33) =="
dd if=/dev/mmcblk0 bs=512 skip=2 count=32 2>/dev/null | base64
echo "== p11 VD-HEADER printable strings =="
dd if=/dev/mmcblk0p11 bs=4096 count=16 2>/dev/null | grep -aoE '[[:print:]]{6,}' | head -100
echo "== p11 first 512 bytes =="
dd if=/dev/mmcblk0p11 bs=512 count=1 2>/dev/null | hexdump -C
echo "== SWU partition/flag references =="
for b in /usr/bin/SWUService /usr/bin/SWUStandalone /usr/bin/SWUAutoUpgrade /usr/bin/SWUVerifierTV; do
  echo "--- $b"
  grep -aoE '(/dev/mmcblk0p[0-9]+|/dev/mmcblk0boot[01]|uImage|dtb\.bin|platform\.img|sign\.bin|systemrw\.img|OS_UPGRADE_FLAG|/system_update|\.standalone)' "$b" 2>/dev/null | sort -u | head -30
done
echo "== boot0 recovery/update words =="
dd if=/dev/mmcblk0boot0 bs=4096 2>/dev/null | grep -aoE '[[:print:]]{4,}' | grep -iE 'recover|update|usb|swu|factory|boot' | head -30
true
