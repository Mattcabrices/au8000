#!/bin/sh
# Run only native test binaries; no Wayland connection or visible app launch.
set -eu
OLD=/opt/usr/local/au8000/releases/0.4-1e1d1f4f0a1f
LOADER="$OLD/runtime/elf-run.dll"
WORK=/tmp/au8000-release-check-__ARTIFACT_SHA256__
mkdir -p "$WORK"
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/checks.tar"
echo '__ARTIFACT_SHA256__  '"$WORK/checks.tar" | sha256sum -c -
tar -xf "$WORK/checks.tar" -C "$WORK"
cd "$WORK"
sha256sum -c SHA256SUMS
echo '== Preserved release 0.4 =='
(cd "$OLD" && sha256sum -c SHA256SUMS)
echo '== Core service state before =='
for unit in connman.service pulseaudio.service source-service.service sdbd.service; do
    state=$(systemctl is-active "$unit" || true)
    echo "$unit=$state"
    [ "$state" = active ] || { echo 'Unexpected baseline; no checks started'; exit 6; }
done
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
failures=0
for test in term-regress files-regress term-baseline apps-baseline; do
    echo "== HEADLESS TEST $test =="
    /usr/bin/dotnet "$LOADER" "$WORK/$test" &
    pid=$!
    ( sleep 60; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
    watchdog=$!
    trap 'kill "$pid" "$watchdog" 2>/dev/null || true' EXIT HUP INT TERM
    result=0
    wait "$pid" || result=$?
    kill "$watchdog" 2>/dev/null || true
    wait "$watchdog" 2>/dev/null || true
    trap - EXIT HUP INT TERM
    echo "HEADLESS_RESULT $test=$result"
    [ "$result" = 0 ] || failures=$((failures+1))
done
echo '== Core service state after =='
for unit in connman.service pulseaudio.service source-service.service sdbd.service; do
    state=$(systemctl is-active "$unit" || true)
    echo "$unit=$state"
    [ "$state" = active ] || failures=$((failures+1))
done
echo "HEADLESS_FAILURES=$failures"
[ "$failures" = 0 ]
