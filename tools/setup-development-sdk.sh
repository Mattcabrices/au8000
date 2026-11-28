#!/bin/sh
set -eu
SDK=/var/tmp/au8000-development-sdk
ARCHIVE=/mnt/c/AU8000/local/portable-platform/alpine-minirootfs-3.22.8-x86_64.tar.gz
EXPECTED=2d7f46af9b7e86ad64ebeba3fe9b75b62dd5b259e708afb2ab21268f627696e5
echo "$EXPECTED  $ARCHIVE" | sha256sum -c -
mkdir -p "$SDK"
if [ ! -f "$SDK/etc/alpine-release" ]; then
    tar -xzf "$ARCHIVE" -C "$SDK"
fi
cp -L /etc/resolv.conf "$SDK/etc/resolv.conf"
for pair in 'null 3' 'zero 5' 'random 8' 'urandom 9'; do
    set -- $pair
    [ -c "$SDK/dev/$1" ] || mknod -m 666 "$SDK/dev/$1" c 1 "$2"
done
chroot "$SDK" /sbin/apk add --no-cache qemu-system-arm weston weston-backend-headless weston-shell-desktop
chroot "$SDK" /usr/bin/qemu-system-arm --version
chroot "$SDK" /usr/bin/weston --version
