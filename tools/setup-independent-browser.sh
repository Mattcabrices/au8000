#!/bin/sh
set -eu
SDK=/var/tmp/au8000-development-sdk
SOURCE="$SDK/tmp/au8000-arm-desktop"
TARGET="$SDK/tmp/au8000-arm-browser"
[ -d "$SOURCE/lib/apk" ]
if [ ! -d "$TARGET" ]; then cp -a "$SOURCE" "$TARGET"; fi
chroot "$SDK" /sbin/apk --root /tmp/au8000-arm-browser --arch armv7 \
    --initdb --no-scripts --no-cache --repositories-file /etc/apk/repositories \
    add netsurf font-dejavu ca-certificates gdk-pixbuf-loaders
cp "$TARGET/lib/apk/db/installed" /mnt/c/AU8000/local/independent-os/browser-package-database.txt
tar -cf /mnt/c/AU8000/local/independent-os/browser-packages.rootfs.tar -C "$TARGET" .
