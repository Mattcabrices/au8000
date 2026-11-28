#!/bin/sh
# Launch the clock+tiles interface prototype through the native loader.
set -u
ROOT=/tmp/au8000-native-probe
LOADER="$ROOT/elf-run.dll"
test -f "$LOADER" || exit 2
WORK=/tmp/au8000-tvui
rm -rf "$WORK"
mkdir -p "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/tvui-prototype" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-tvui/tvui-prototype' | sha256sum -c - || exit 5
chmod 755 "$WORK/tvui-prototype"

export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1

start=$(date +%s)
/usr/bin/dotnet "$LOADER" "$WORK/tvui-prototype" --path /run/wayland-0 --max-seconds 120 &
pid=$!
( sleep 180; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
watchdog=$!
wait "$pid"
rc=$?
kill "$watchdog" 2>/dev/null
wait "$watchdog" 2>/dev/null
echo "tvui rc: $rc elapsed: $(( $(date +%s) - start ))s"
true
