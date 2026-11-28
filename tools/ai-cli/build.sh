#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
TARGET=$1
OUT=$2
mkdir -p "$OUT/net"
ALPINE="$ROOT/local/downloads/alpine-minirootfs-3.22.8-armv7.tar.gz"
(cd "$(dirname "$ALPINE")" && sha256sum -c "$(basename "$ALPINE").sha256" >/dev/null)
tar -xzOf "$ALPINE" ./etc/ssl/certs/ca-certificates.crt > "$OUT/net/cacert.pem"
cp "$ROOT/tools/ai-cli/deepseek-net.zig" "$OUT/net/"
cp "$ROOT/tools/ai-cli/agent-tools.json" "$OUT/net/"
ZIG="$ROOT/local/toolchains/zig-0.17.1/zig"
"$ZIG" build-obj -target "$TARGET" -O ReleaseSafe -lc -fno-PIC "$OUT/net/deepseek-net.zig" -femit-bin="$OUT/deepseek-net.o"
"$ZIG" cc -target "$TARGET" -static -O2 -Wall -Werror -DCC_CONVO_MAX_TURNS=1000 "-DCC_CONVO_MAX_BYTES=(3u*1024u*1024u)" "$ROOT/tools/ai-cli/deepseek-cli.c" "$ROOT/tools/claude-app/claude-core.c" "$OUT/deepseek-net.o" -o "$OUT/deepseek-cli"
sha256sum "$OUT/deepseek-cli"
