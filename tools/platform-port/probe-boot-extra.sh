#!/bin/sh
# Read-only boot metadata probe: signature/VD partitions and the boot DTB bytes.
set -u
echo "== sign/VD partition hashes =="
sha256sum /dev/mmcblk0p9 /dev/mmcblk0p10 /dev/mmcblk0p11 2>&1
echo "== VD-HEADER first 128 bytes =="
dd if=/dev/mmcblk0p11 bs=128 count=1 2>/dev/null | hexdump -C
echo "== p8 boot DTB base64 (72674 bytes) =="
dd if=/dev/mmcblk0p8 bs=72674 count=1 2>/dev/null | base64
true
