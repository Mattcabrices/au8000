#!/bin/sh
# Build and run app-settings tests (host zig, zig-ubsan, gcc-asan if present),
# build ARM candidates, and record hashes. Run inside Arch WSL. No network.
set -eu
ROOT=/mnt/c/AU8000
ZIG=$ROOT/local/toolchains/zig-0.17.1/zig
SRC=$ROOT/tools/app-settings
OUT=$ROOT/local/app-settings/build
mkdir -p "$OUT"
export TMPDIR=$(mktemp -d /tmp/au8set-run.XXXXXX)   # real Linux fs (symlinks/modes work)
T="timeout 60"
W="-std=c99 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -UNDEBUG"
echo "== zig host"
$T $ZIG cc -target x86_64-linux-musl -static -O1 $W -o "$OUT/test-settings-host" "$SRC/test-settings.c"
$T "$OUT/test-settings-host"
echo "== zig ubsan"
$T $ZIG cc -target x86_64-linux-musl -static -O1 $W -fsanitize=undefined -fsanitize-trap=undefined -o "$OUT/test-settings-ubsan" "$SRC/test-settings.c"
$T "$OUT/test-settings-ubsan"
if command -v gcc >/dev/null 2>&1; then
  echo "== gcc asan"
  $T gcc -O1 -g $W -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all -o "$OUT/test-settings-asan" "$SRC/test-settings.c"
  $T "$OUT/test-settings-asan"
else echo "== gcc asan UNAVAILABLE"; fi
if [ "$(id -u)" = 0 ] && command -v setpriv >/dev/null 2>&1; then
  echo "== zig host as uid 65534 (exercises read-only-directory failure)"
  U=$(mktemp -d /tmp/au8set-nobody.XXXXXX); chmod 0777 "$U"
  TMPDIR=$U $T setpriv --reuid=65534 --regid=65534 --clear-groups "$OUT/test-settings-host" | grep -E "read-only|SETTINGS_TESTS_OK"
  rmdir "$U"
fi
echo "== arm"
$T $ZIG cc -target arm-linux-musleabihf -static -O2 $W -o "$OUT/test-settings-arm" "$SRC/test-settings.c"
file "$OUT/test-settings-arm" 2>/dev/null || true
rmdir "$TMPDIR" 2>/dev/null || true
echo "== hashes"
cd $ROOT && sha256sum tools/app-settings/* local/app-settings/build/test-settings-*
