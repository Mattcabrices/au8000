#!/bin/sh
set -eu
SDK=/var/tmp/au8000-development-sdk
TARGET="$SDK/tmp/au8000-arm-desktop"
ARCHIVE=/mnt/c/AU8000/local/downloads/alpine-minirootfs-3.22.8-armv7.tar.gz
echo 'a641f002abf617db94379110ffa798e0ed9903dbcec2bb1caa79df1fc7af8e8c  '"$ARCHIVE" | sha256sum -c -
mkdir -p "$TARGET"
# ARMv7 repositories use different signing keys than the x86_64 SDK.
# Extract only keys from the already verified official ARM minirootfs.
tar -xzf "$ARCHIVE" -C "$TARGET" --wildcards './etc/apk/keys/*.pub'
chroot "$SDK" /sbin/apk --root /tmp/au8000-arm-desktop --arch armv7 \
    --initdb --no-scripts --no-cache --repositories-file /etc/apk/repositories \
    add alpine-baselayout busybox weston weston-backend-headless weston-shell-desktop
cp "$TARGET/lib/apk/db/installed" /mnt/c/AU8000/local/independent-os/desktop-package-database.txt
tar -cf /mnt/c/AU8000/local/independent-os/desktop-packages.rootfs.tar -C "$TARGET" .
