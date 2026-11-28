#!/bin/sh
# Run the vendor-GEM probe through the installed 0.6 loader.
# No display attachment, no service changes, bounded by an external watchdog.
set -u
REL=/opt/usr/local/au8000/releases/0.6-1519af9ab649
LOADER="$REL/runtime/elf-run.dll"
test -f "$LOADER" || { echo "loader missing: $LOADER"; exit 2; }
WORK=/tmp/au8000-gem-probe
rm -rf "$WORK"
mkdir -p "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/probe" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-gem-probe/probe' | sha256sum -c - || exit 5
chmod 755 "$WORK/probe"
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
/usr/bin/dotnet "$LOADER" "$WORK/probe" --all &
pid=$!
( sleep 30; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
watchdog=$!
wait "$pid"
rc=$?
kill "$watchdog" 2>/dev/null
wait "$watchdog" 2>/dev/null
echo "probe rc: $rc"
true
