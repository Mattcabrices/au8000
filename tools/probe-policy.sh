#!/bin/sh
# Run the tizen_policy isolation probe through the native loader.
set -u
ROOT=/tmp/au8000-native-probe
LOADER="$ROOT/elf-run.dll"
test -f "$LOADER" || exit 2
WORK=/tmp/au8000-policy
rm -rf "$WORK"
mkdir -p "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/wayland-policy-probe" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-policy/wayland-policy-probe' | sha256sum -c - || exit 5
chmod 755 "$WORK/wayland-policy-probe"

export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1

run_limited() {
  limit=$1
  shift
  "$@" &
  pid=$!
  ( sleep "$limit"; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
  watchdog=$!
  wait "$pid"
  rc=$?
  kill "$watchdog" 2>/dev/null
  wait "$watchdog" 2>/dev/null
  return $rc
}

run_limited 60 /usr/bin/dotnet "$LOADER" "$WORK/wayland-policy-probe"
echo "policy probe rc: $?"
true
