#!/bin/sh
set -eu
LOADER=/tmp/au8000-native-probe/elf-run.dll
WORK=/tmp/au8000-small-window
mkdir -p "$WORK"
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/window"
echo '__ARTIFACT_SHA256__  /tmp/au8000-small-window/window' | sha256sum -c -
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
/usr/bin/dotnet "$LOADER" "$WORK/window" /run/wayland-0 45 &
pid=$!
( sleep 55; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
watchdog=$!
set +e
wait "$pid"
rc=$?
kill "$watchdog" 2>/dev/null
wait "$watchdog" 2>/dev/null
echo "normal window exit: $rc"
exit "$rc"
