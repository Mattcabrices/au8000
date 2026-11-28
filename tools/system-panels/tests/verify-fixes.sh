#!/bin/sh
# Apply proposed-fixes.patch to a private copy and run the suite with --strict (XFAILs must pass).
#   sh /mnt/c/AU8000/tools/system-panels/tests/verify-fixes.sh
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ZIG=${ZIG:-/mnt/c/AU8000/local/toolchains/zig-0.17.1/zig}
W=$(mktemp -d /tmp/sysdata-fix.XXXXXX); mkdir -p "$W/tools/system-panels/tests" "$W/tmp"
cp "$HERE/../sysdata.c" "$HERE/../sysdata.h" "$W/tools/system-panels/"
cp "$HERE/test_sysdata.c" "$W/tools/system-panels/tests/"
(cd "$W" && patch -p1 --quiet < "$HERE/proposed-fixes.patch")
rc=0
for cfg in "x86_64-linux-musl -O1" "x86_64-linux-musl -O1 -fsanitize=undefined -fsanitize-trap=undefined"; do
  set -- $cfg; tgt=$1; shift
  $ZIG cc -target $tgt -static "$@" -Wall -Wextra -Wno-unused-function -UNDEBUG -o "$W/t" "$W/tools/system-panels/tests/test_sysdata.c"
  TMPDIR="$W/tmp" "$W/t" --strict | tail -1 || rc=1
done
gcc -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -o "$W/t" "$W/tools/system-panels/tests/test_sysdata.c"
TMPDIR="$W/tmp" "$W/t" --strict --live | grep -E '^(FAIL|XPASS|RESULT)' || rc=1
rm -rf "$W"; exit $rc
