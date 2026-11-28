#!/bin/sh
# Build and run the offline GEM failure-path tests (host, plus 32-bit if zig is present).
set -eu
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
mkdir -p local/platform-port
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I tools/platform-port -I local/includes \
    tools/platform-port/gem-failure-test.c \
    -o local/platform-port/gem-failure-test
./local/platform-port/gem-failure-test

ZIG=local/toolchains/zig-0.17.1/zig
if [ -x "$ZIG" ]; then
    "$ZIG" cc -target x86-linux-musl -std=c11 -Wall -Wextra -Werror -O1 \
        -I tools/platform-port -I local/includes \
        tools/platform-port/gem-failure-test.c \
        -o local/platform-port/gem-failure-test32
    ./local/platform-port/gem-failure-test32
fi
