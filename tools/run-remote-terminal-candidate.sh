#!/bin/sh
set -eu
WORK=/tmp/au8000-remote-terminal
mkdir -p "$WORK"
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/tvui"
echo '__ARTIFACT_SHA256__  '"$WORK/tvui" | sha256sum -c -
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
LOADER=/opt/usr/local/au8000/releases/0.3-90f8c9983032/runtime/elf-run.dll
/usr/bin/dotnet "$LOADER" "$WORK/tvui" --selftest-apps
/usr/bin/dotnet "$LOADER" "$WORK/tvui" --app terminal --max-seconds 120 &
pid=$!
( sleep 150; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
watchdog=$!
trap 'kill "$pid" "$watchdog" 2>/dev/null || true' EXIT HUP INT TERM
result=0
wait "$pid" || result=$?
kill "$watchdog" 2>/dev/null || true
wait "$watchdog" 2>/dev/null || true
echo "Remote terminal UI exit=$result"
exit "$result"
