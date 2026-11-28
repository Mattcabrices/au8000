#!/bin/sh
# Build the independent runtime slice for the host and for static ARMv7.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
SRC="$ROOT/tools/os-platform"
OUT=${AU_PLATFORM_BUILD:-"$ROOT/local/os-platform-hardening/build"}
CC=${CC:-cc}
ZIG=${ZIG:-$ROOT/local/toolchains/zig-0.17.1/zig}
CFLAGS='-std=c11 -Wall -Wextra -Werror -O2'
mkdir -p "$OUT/host" "$OUT/arm"

"$CC" $CFLAGS "$SRC/au-init.c" -o "$OUT/host/au-init"
"$CC" $CFLAGS "$SRC/au-demo.c" -o "$OUT/host/au-demo"

if [ ! -x "$ZIG" ]; then
    echo "zig toolchain missing: $ZIG" >&2
    exit 3
fi
"$ZIG" cc -target arm-linux-musleabihf -static $CFLAGS \
    "$SRC/au-init.c" -o "$OUT/arm/au-init"
"$ZIG" cc -target arm-linux-musleabihf -static $CFLAGS \
    "$SRC/au-demo.c" -o "$OUT/arm/au-demo"

( cd "$OUT" && sha256sum host/au-init host/au-demo arm/au-init arm/au-demo \
    > SHA256SUMS && cat SHA256SUMS )
