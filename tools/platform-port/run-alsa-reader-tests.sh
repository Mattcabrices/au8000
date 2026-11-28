#!/bin/sh
# Build and run the offline ALSA reader fixture tests.
set -eu
cd "$(dirname "$0")/../.."
CC=${CC:-cc}
mkdir -p local/platform-port
"$CC" -std=c11 -Wall -Wextra -Werror -O1 -I tools/platform-port \
    tools/platform-port/alsa-ctl-fixture-test.c \
    tools/platform-port/alsa-ctl-reader.c \
    -o local/platform-port/alsa-ctl-fixture-test
./local/platform-port/alsa-ctl-fixture-test
