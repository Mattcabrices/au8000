#!/bin/sh
set -eu
WORK=/tmp/au8000-apps-candidate
mkdir -p "$WORK"
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/tvui"
echo '__ARTIFACT_SHA256__  '"$WORK/tvui" | sha256sum -c -
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
LOADER=/opt/usr/local/au8000/releases/0.2-d7e14ac2d6f5/runtime/elf-run.dll
/usr/bin/dotnet "$LOADER" "$WORK/tvui" --selftest-apps
/usr/bin/dotnet "$LOADER" "$WORK/tvui" --app apps --max-seconds 120 &
pid=$!
( sleep 150; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
watchdog=$!
trap 'kill "$pid" "$watchdog" 2>/dev/null || true' EXIT HUP INT TERM
result=0
wait "$pid" || result=$?
kill "$watchdog" 2>/dev/null || true
wait "$watchdog" 2>/dev/null || true
echo "Apps UI exit=$result"
exit "$result"
