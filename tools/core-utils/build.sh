#!/bin/sh
# Build au-system host/ARM/sanitizer variants into local/core-utils/. Run inside Arch WSL.
set -eu
ROOT=/mnt/c/AU8000
SRC=$ROOT/tools/core-utils/au-system.c
OUT=$ROOT/local/core-utils
ZIG=$ROOT/local/toolchains/zig-0.17.1/zig
mkdir -p "$OUT"
export ZIG_GLOBAL_CACHE_DIR="$OUT/.zig-cache" ZIG_LOCAL_CACHE_DIR="$OUT/.zig-cache"
W="-Wall -Wextra -Werror"
set -x
timeout 300 "$ZIG" cc -target arm-linux-musleabihf -static -O2 $W -o "$OUT/au-system-armv7" "$SRC"
timeout 300 "$ZIG" cc -target x86_64-linux-musl -static -O1 -Wall -UNDEBUG $W -o "$OUT/au-system-host" "$SRC"
timeout 300 "$ZIG" cc -target x86_64-linux-musl -static -O1 -UNDEBUG $W -fsanitize=undefined -fsanitize-trap=undefined -o "$OUT/au-system-zig-ubsan" "$SRC"
if command -v gcc >/dev/null; then
  timeout 300 gcc -O1 -g -UNDEBUG $W -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all -Wno-format-truncation -o "$OUT/au-system-gcc-asan" "$SRC"
fi
set +x
cd "$OUT"
sha256sum "$SRC" au-system-armv7 au-system-host
file au-system-armv7 au-system-host 2>/dev/null || true
