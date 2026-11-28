#!/bin/sh
# Build avbench (static ARMv7) against out-arm. Output: local/player/avbench-armv7
set -eu
Z=/mnt/c/AU8000/local/toolchains/zig-0.17.1/zig
O=$HOME/au8000-player/out-arm
mkdir -p /mnt/c/AU8000/local/player
$Z cc -target arm-linux-musleabihf -mcpu=cortex_a15 -static -O2 -Wall -I$O/include /mnt/c/AU8000/tools/player/avbench.c \
  -L$O/lib -lavformat -lavcodec -lswscale -lavresample -lavutil -lm -lpthread -o /mnt/c/AU8000/local/player/avbench-armv7
ls -l /mnt/c/AU8000/local/player/avbench-armv7; sha256sum /mnt/c/AU8000/local/player/avbench-armv7
