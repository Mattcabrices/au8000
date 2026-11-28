#!/bin/sh
# Run the headless vendor-GEM render test through the installed 0.6 loader.
set -u
REL=/opt/usr/local/au8000/releases/0.6-1519af9ab649
LOADER="$REL/runtime/elf-run.dll"
test -f "$LOADER" || { echo "loader missing: $LOADER"; exit 2; }
WORK=/tmp/au8000-gem-render
rm -rf "$WORK"
mkdir -p "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/test" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-gem-render/test' | sha256sum -c - || exit 5
chmod 755 "$WORK/test"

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
run_limited 30 /usr/bin/dotnet "$LOADER" "$WORK/test"
rc=$?
echo "1920x1080 rc=$rc elapsed=$(( $(date +%s) - start ))s"

if [ "$rc" -ne 0 ]; then
  run_limited 30 /usr/bin/dotnet "$LOADER" "$WORK/test" 1280 720
  echo "1280x720 rc=$?"
fi
true
