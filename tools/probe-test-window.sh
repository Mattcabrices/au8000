#!/bin/sh
# Run the fullscreen Wayland test window through the native loader.
set -u
ROOT=/tmp/au8000-native-probe
LOADER="$ROOT/elf-run.dll"
test -f "$LOADER" || exit 2
WORK=/tmp/au8000-testwindow
test ! -e "$WORK" || exit 3
mkdir "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/wayland-test-window" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-testwindow/wayland-test-window' | sha256sum -c - || exit 5
chmod 755 "$WORK/wayland-test-window"

export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1

start=$(date +%s)
/usr/bin/dotnet "$LOADER" "$WORK/wayland-test-window" /run/wayland-0 12 &
pid=$!
( sleep 60; kill -9 "$pid" 2>/dev/null ) &
watchdog=$!
wait "$pid"
rc=$?
kill "$watchdog" 2>/dev/null
wait "$watchdog" 2>/dev/null
echo "test window rc: $rc elapsed: $(( $(date +%s) - start ))s"
true
