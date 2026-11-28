#!/bin/sh
# Run the static seat probe through the native trampoline loader.
set -u
ROOT=/tmp/au8000-native-probe
LOADER="$ROOT/elf-run.dll"
test -f "$LOADER" || exit 2
WORK=/tmp/au8000-seat
test ! -e "$WORK" || exit 3
mkdir "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/wayland-seat-probe" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-seat/wayland-seat-probe' | sha256sum -c - || exit 5
chmod 755 "$WORK/wayland-seat-probe"

export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1

run_limited() {
  limit=$1
  shift
  "$@" &
  pid=$!
  ( sleep "$limit"; kill -9 "$pid" 2>/dev/null ) &
  watchdog=$!
  wait "$pid"
  rc=$?
  kill "$watchdog" 2>/dev/null
  wait "$watchdog" 2>/dev/null
  return $rc
}

start=$(date +%s)
run_limited 45 /usr/bin/dotnet "$LOADER" "$WORK/wayland-seat-probe" /run/wayland-0
echo "seat probe rc: $? elapsed: $(( $(date +%s) - start ))s"
true
