#!/bin/sh
# Reproducible Samsung 4.1.10 Nike.M kernel build baseline.
#
# Requires a CLEAN source tree for the out-of-tree build: the shipped Samsung
# include/config + include/generated must be backed up and removed first (see
# userspace/platform-port-kernel-baseline.md). This script never deletes source
# files or touches the TV.
#
# Usage:
#   SOURCE=/path/linux-4.1.10 OUT=/path/build CROSS=/path/bin/arm-...- \
#       sh tools/board-research/build-kernel-baseline.sh
set -u

SOURCE=${SOURCE:-/mnt/c/AU8000/local/board-research/kernel/linux-4.1.10}
OUT=${OUT:-/opt/build/au8000-kernel-nike}
CROSS=${CROSS:-/opt/toolchains/au8000/root/armv7-eabihf--glibc--stable-2020.08-1/bin/arm-buildroot-linux-gnueabihf-}
JOBS=${JOBS:-$(nproc)}
HOSTFLAGS=${HOSTFLAGS:-'-Wall -Wmissing-prototypes -Wstrict-prototypes -O2 -fomit-frame-pointer -std=gnu89 -fcommon'}
SRCABS=$(cd "$SOURCE" && pwd)
KCFLAGS=${KCFLAGS:-"-I$SRCABS/kernel/t2ddebugd -I$SRCABS/kernel/t2ddebugd/include -I$SRCABS/kernel/t2ddebugd/include/t2ddebugd"}
LOG="$OUT/build-baseline.log"

fail=0
note() { printf '%s\n' "$*"; }
run() {
    note "+ $*"
    "$@" || { rc=$?; note "FAILED rc=$rc: $*"; fail=1; }
}

test -f "$SOURCE/Makefile" || { echo "source tree missing: $SOURCE" >&2; exit 2; }
test -x "${CROSS}gcc" || { echo "cross gcc missing: ${CROSS}gcc" >&2; exit 2; }
if [ -e "$SOURCE/include/config" ] || [ -e "$SOURCE/include/generated" ]; then
    echo "source tree still contains include/config or include/generated." >&2
    echo "Back them up and remove them before an O= build; see the baseline report." >&2
    exit 3
fi
mkdir -p "$OUT" || exit 4

exec 3>&1
{
    note "SOURCE=$SOURCE"
    note "OUT=$OUT"
    note "CROSS=$CROSS"
    note "HOSTFLAGS=$HOSTFLAGS"
    note "KCFLAGS=$KCFLAGS"
    note "date=$(date -Iseconds)"
    note "cross=$(${CROSS}gcc --version | head -1)"
    run make -C "$SOURCE" O="$OUT" ARCH=arm CROSS_COMPILE="$CROSS" \
        HOSTCFLAGS="$HOSTFLAGS" KCFLAGS="$KCFLAGS" Nike.M-Tizen_release_defconfig
    run make -C "$SOURCE" O="$OUT" ARCH=arm CROSS_COMPILE="$CROSS" \
        HOSTCFLAGS="$HOSTFLAGS" KCFLAGS="$KCFLAGS" -j"$JOBS" zImage -k
    run make -C "$SOURCE" O="$OUT" ARCH=arm CROSS_COMPILE="$CROSS" \
        HOSTCFLAGS="$HOSTFLAGS" KCFLAGS="$KCFLAGS" -j"$JOBS" modules -k
    run make -C "$SOURCE" O="$OUT" ARCH=arm CROSS_COMPILE="$CROSS" \
        HOSTCFLAGS="$HOSTFLAGS" KCFLAGS="$KCFLAGS" -j"$JOBS" dtbs -k
    for f in arch/arm/boot/zImage vmlinux System.map .config Module.symvers; do
        if [ -f "$OUT/$f" ]; then
            note "$(sha256sum "$OUT/$f")"
        else
            note "MISSING $OUT/$f"
        fi
    done
} 2>&1 | tee "$LOG" >&3

note "log=$LOG"
exit "$fail"
