#!/bin/sh
# Build voice-input statically. build.sh TARGET OUTDIR [extra cc flags...]
# TARGET: x86_64-linux-musl (host tests) or arm-linux-musleabihf (TV).
# The Mozilla root store is taken from the hash-pinned Alpine minirootfs the
# project already uses for the chat apps, and embedded in the binary.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
ZIG=${ZIG:-$ROOT/local/toolchains/zig-0.17.1/zig}
TARGET=$1
OUT=$2
shift 2
mkdir -p "$OUT/net"
ALPINE=$ROOT/local/downloads/alpine-minirootfs-3.22.8-armv7.tar.gz
(cd "$(dirname "$ALPINE")" && sha256sum -c "$(basename "$ALPINE").sha256" >/dev/null)
tar -xzOf "$ALPINE" ./etc/ssl/certs/ca-certificates.crt > "$OUT/net/cacert.pem"
cp "$HERE/voice-net.zig" "$OUT/net/voice-net.zig"
export ZIG_GLOBAL_CACHE_DIR=${ZIG_GLOBAL_CACHE_DIR:-$ROOT/local/build/zig-cache-voice}
export ZIG_LOCAL_CACHE_DIR=$ZIG_GLOBAL_CACHE_DIR
if [ "$TARGET" = arm-linux-musleabihf ]; then ZCPU=-mcpu=cortex_a15; CCPU=-mcpu=cortex_a15; else ZCPU=; CCPU=; fi
"$ZIG" build-obj -target "$TARGET" $ZCPU -O ReleaseSafe -lc -fno-PIC \
    "$OUT/net/voice-net.zig" -femit-bin="$OUT/voice-net.o"
"$ZIG" cc -target "$TARGET" $CCPU -static -O2 -Wall -Wextra -Werror "$@" \
    "$HERE/voice_cli.c" "$HERE/wav.c" "$HERE/auc1.c" \
    "$OUT/voice-net.o" -lm -o "$OUT/voice-input"
sha256sum "$OUT/net/cacert.pem" "$OUT/voice-net.o" "$OUT/voice-input"
file "$OUT/voice-input" 2>/dev/null || true
