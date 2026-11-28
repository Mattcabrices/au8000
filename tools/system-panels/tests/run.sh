#!/bin/sh
# Reproducible runner for sysdata tests. Run inside Arch WSL:
#   sh /mnt/c/AU8000/tools/system-panels/tests/run.sh [--strict]
# Builds: zig x86_64 musl -O1, zig UBSan (trap), gcc ASan+UBSan, zig ARMv7 static (run under qemu-arm-static if present).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ZIG=${ZIG:-/mnt/c/AU8000/local/toolchains/zig-0.17.1/zig}
STAMP=$(date -u +%Y%m%dT%H%M%SZ)
OUT=${OUT:-/mnt/c/AU8000/local/system-panels-tests/$STAMP}
mkdir -p "$OUT"
export TMPDIR=$(mktemp -d /tmp/sysdata-tests.XXXXXX)   # Linux fs, not /mnt/c (permissions, readdir semantics)
SRC="$HERE/test_sysdata.c"
W="-std=c11 -Wall -Wextra -Wno-unused-function -UNDEBUG -I$HERE/.."
rc=0
{
  echo "date: $STAMP"; uname -srm; echo "euid: $(id -u)"
  echo "zig: $($ZIG version)"; gcc --version | head -1
  command -v qemu-arm-static >/dev/null && qemu-arm-static --version | head -1
  sha256sum "$HERE/../sysdata.c" "$HERE/../sysdata.h" "$SRC"
} > "$OUT/env.txt" 2>&1
cat "$OUT/env.txt"
build_run() { # name, run-prefix, extra-args, compile...
  name=$1; shift; pre=$1; shift; args=$1; shift
  if ! "$@" -o "$OUT/$name" "$SRC" > "$OUT/$name.build.log" 2>&1; then
    echo "BUILD FAIL $name"; cat "$OUT/$name.build.log"; rc=1; return; fi
  [ -s "$OUT/$name.build.log" ] && { echo "--- $name warnings"; cat "$OUT/$name.build.log"; }
  # shellcheck disable=SC2086
  timeout 300 $pre "$OUT/$name" $args > "$OUT/$name.log" 2>&1; r=$?
  echo "$name exit=$r: $(tail -1 "$OUT/$name.log")"
  grep -E '^(FAIL|XFAIL|XPASS|SKIP|INFO)' "$OUT/$name.log" | sed "s/^/  [$name] /"
  [ $r -ne 0 ] && rc=1
}
STRICT=${1:-}
build_run zig-x86_64 "" "$STRICT --live" $ZIG cc -target x86_64-linux-musl -static -O1 $W
build_run zig-ubsan  "" "$STRICT" $ZIG cc -target x86_64-linux-musl -static -O1 -g $W -fsanitize=undefined -fsanitize-trap=undefined
build_run gcc-asan   "" "$STRICT --live" gcc -O1 -g $W -fsanitize=address,undefined -fno-sanitize-recover=all
# Permission-denied cases are skipped as root; re-run the plain build as an unprivileged uid if possible.
if [ "$(id -u)" = 0 ] && command -v setpriv >/dev/null && [ -x "$OUT/zig-x86_64" ]; then
  U=$(mktemp -d /tmp/sysdata-nobody.XXXXXX); chmod 1777 "$U"; cp "$OUT/zig-x86_64" "$U/t"; chmod 755 "$U/t"
  TMPDIR=$U timeout 300 setpriv --reuid=65534 --regid=65534 --clear-groups "$U/t" $STRICT > "$OUT/zig-x86_64-nobody.log" 2>&1; r=$?
  echo "zig-x86_64 as uid 65534 exit=$r: $(tail -1 "$OUT/zig-x86_64-nobody.log")"
  grep -E '^(FAIL|XFAIL|XPASS|SKIP)' "$OUT/zig-x86_64-nobody.log" | sed 's/^/  [nobody] /'
  [ $r -ne 0 ] && rc=1; rm -rf "$U"
fi
if $ZIG cc -target arm-linux-musleabihf -static -O2 $W -o "$OUT/zig-armv7" "$SRC" > "$OUT/zig-armv7.build.log" 2>&1; then
  file "$OUT/zig-armv7" | sed 's/^.*: //' > "$OUT/zig-armv7.file"; echo "armv7 build ok: $(cat "$OUT/zig-armv7.file" | cut -c1-80)"
  if command -v qemu-arm-static >/dev/null; then
    timeout 300 qemu-arm-static "$OUT/zig-armv7" $STRICT > "$OUT/zig-armv7.log" 2>&1; r=$?
    echo "zig-armv7(qemu) exit=$r: $(tail -1 "$OUT/zig-armv7.log")"
    grep -E '^(FAIL|XFAIL|XPASS|SKIP)' "$OUT/zig-armv7.log" | sed 's/^/  [armv7] /'
    [ $r -ne 0 ] && rc=1
  else echo "qemu-arm-static unavailable: armv7 compile-only"; fi
else echo "BUILD FAIL armv7"; cat "$OUT/zig-armv7.build.log"; rc=1; fi
rm -rf "$TMPDIR"
echo "artifacts: $OUT  overall rc=$rc"
exit $rc
