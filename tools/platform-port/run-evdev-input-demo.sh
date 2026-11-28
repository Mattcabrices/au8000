#!/bin/sh
# Run the passive evdev input demo through the installed 0.6 loader.
# It only opens and reads; no EVIOCGRAB and no event injection.
set -u
REL=/opt/usr/local/au8000/releases/0.6-1519af9ab649
LOADER="$REL/runtime/elf-run.dll"
test -f "$LOADER" || { echo "loader missing: $LOADER"; exit 2; }
WORK=/tmp/au8000-evdev-demo
rm -rf "$WORK"
mkdir -p "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/demo" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-evdev-demo/demo' | sha256sum -c - || exit 5
chmod 755 "$WORK/demo"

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

start=$(date +%s)
run_limited 25 /usr/bin/dotnet "$LOADER" "$WORK/demo" --seconds 15 --remotes-only
rc=$?
echo "evdev-demo rc=$rc elapsed=$(( $(date +%s) - start ))s"
true
