#!/bin/sh
set -eu
WORK=/tmp/au8000-drm-private-buffer
mkdir -p "$WORK"
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/drm-buffer-probe"
echo '__ARTIFACT_SHA256__  '"$WORK/drm-buffer-probe" | sha256sum -c -
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
/usr/bin/dotnet /opt/usr/local/au8000/releases/0.3-90f8c9983032/runtime/elf-run.dll "$WORK/drm-buffer-probe" &
pid=$!
( sleep 20; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
watchdog=$!
trap 'kill "$pid" "$watchdog" 2>/dev/null || true' EXIT HUP INT TERM
result=0
wait "$pid" || result=$?
kill "$watchdog" 2>/dev/null || true
wait "$watchdog" 2>/dev/null || true
exit "$result"
