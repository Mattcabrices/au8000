#!/bin/sh
set -u
ROOT=/tmp/au8000-alpine-probe
test ! -e "$ROOT" || exit 2
mkdir "$ROOT" || exit 2
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$ROOT/rootfs.tar.gz" || exit 3
echo '__ARTIFACT_SHA256__  /tmp/au8000-alpine-probe/rootfs.tar.gz' | sha256sum -c - || exit 4
tar -xzf "$ROOT/rootfs.tar.gz" -C "$ROOT" || exit 5
echo '== Native Alpine binary properties =='
file "$ROOT/bin/busybox" "$ROOT/lib/ld-musl-armhf.so.1"
echo '== Native Alpine chroot =='
chroot "$ROOT" /bin/busybox echo ALPINE_NATIVE_OK
echo "native chroot exit: $?"
echo '== Existing loader with musl loader =='
/lib/ld-linux.so.3 "$ROOT/lib/ld-musl-armhf.so.1" --library-path "$ROOT/lib" "$ROOT/bin/busybox" echo ALPINE_LOADER_OK
echo "loader exit: $?"
echo '== Existing loader with copied stock executable =='
/lib/ld-linux.so.3 /tmp/au8000-exec-probe/true
echo "stock loader exit: $?"
echo '== Free space =='
du -sk "$ROOT"
true
