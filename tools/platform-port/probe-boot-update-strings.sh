#!/bin/sh
# Read-only: full VD-HEADER and SWU context around boot/update paths.
set -u
echo "== p11 full base64 (65536 bytes) =="
dd if=/dev/mmcblk0p11 bs=65536 count=1 2>/dev/null | base64
echo "== SWU update-path contexts =="
for b in /usr/bin/SWUService /usr/bin/SWUStandalone /usr/bin/SWUAutoUpgrade /usr/bin/SWUVerifierTV; do
  echo "--- $b"
  grep -aoE '.{0,70}(/dev/mmcblk0boot[01]|uImage|dtb\.bin|platform\.img|sign\.bin|OS_UPGRADE_FLAG|/system_update|\.standalone).{0,70}' "$b" 2>/dev/null | head -50
done
true
