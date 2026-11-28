#!/bin/sh
# Run the patched UI's --gem-selftest (no Wayland, no display) through 0.6.
set -u
REL=/opt/usr/local/au8000/releases/0.6-1519af9ab649
LOADER="$REL/runtime/elf-run.dll"
test -f "$LOADER" || { echo "loader missing: $LOADER"; exit 2; }
WORK=/tmp/au8000-gem-ui
rm -rf "$WORK"
mkdir -p "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/tvui" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-gem-ui/tvui' | sha256sum -c - || exit 5
chmod 755 "$WORK/tvui"
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
/usr/bin/dotnet "$LOADER" "$WORK/tvui" --gem-selftest &
pid=$!
( sleep 30; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
watchdog=$!
wait "$pid"
rc=$?
kill "$watchdog" 2>/dev/null
wait "$watchdog" 2>/dev/null
echo "gem ui selftest rc: $rc"
true
