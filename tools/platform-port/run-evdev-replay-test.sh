#!/bin/sh
# Build and run the offline evdev replay/filter/error tests.
set -eu
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
mkdir -p local/platform-port
"$CC" -std=c11 -Wall -Wextra -Werror -O1 -I tools/platform-port \
    tools/platform-port/evdev-replay-test.c \
    tools/platform-port/tvui-evdev.c \
    -o local/platform-port/evdev-replay-test
./local/platform-port/evdev-replay-test
