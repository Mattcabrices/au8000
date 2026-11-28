#!/bin/sh
# Run the static ARM Wayland probe through the native trampoline loader.
# Reuses the loader staged by probe-native-loader.sh.
set -u
ROOT=/tmp/au8000-native-probe
LOADER="$ROOT/elf-run.dll"
test -f "$LOADER" || exit 2
WORK=/tmp/au8000-wayland
test ! -e "$WORK" || exit 3
mkdir "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/wayland-probe" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-wayland/wayland-probe' | sha256sum -c - || exit 5
chmod 755 "$WORK/wayland-probe"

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
run_limited 45 /usr/bin/dotnet "$LOADER" "$WORK/wayland-probe" /run/wayland-0
echo "wayland probe rc: $? elapsed: $(( $(date +%s) - start ))s"
true
