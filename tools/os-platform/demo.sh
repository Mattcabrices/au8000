#!/bin/sh
# Reproduce the independent-runtime slice: build, host tests, initramfs, QEMU.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
sh tools/os-platform/build.sh
python3 -I tools/os-platform/test-au-init.py
python3 -I tools/os-platform/test-hardening.py
python3 -I tools/os-platform/make-initramfs.py
python3 -I tools/os-platform/run-qemu-demo.py
