#!/bin/sh
# Corrected loader probe: no dependency on the stock TV's missing `timeout`.
# A shell watchdog bounds each loader run. Everything happens under /tmp.
set -u
ROOT=/tmp/au8000-native-probe
test ! -e "$ROOT" || exit 2
mkdir "$ROOT" || exit 2
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$ROOT/loader.tar" || exit 3
echo '__ARTIFACT_SHA256__  /tmp/au8000-native-probe/loader.tar' | sha256sum -c - || exit 4
tar -xf "$ROOT/loader.tar" -C "$ROOT" || exit 5

export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
LOADER="$ROOT/elf-run.dll"
BB="$ROOT/busybox.static"

run_limited() {
  limit=$1
  shift
  "$@" &
  pid=$!
  ( sleep "$limit"; kill -9 "$pid" 2>/dev/null ) &
  watchdog=$!
  wait "$pid"
  rc=$?
  kill "$watchdog" 2>/dev/null
  wait "$watchdog" 2>/dev/null
  return $rc
}

echo '== host identity =='
cat /etc/prd_info.ini 2>/dev/null | head -5
echo '== dotnet baseline timing =='
start=$(date +%s)
/usr/bin/dotnet --version
echo "dotnet rc: $? elapsed: $(( $(date +%s) - start ))s"
echo '== loader usage (no target) =='
start=$(date +%s)
run_limited 30 /usr/bin/dotnet "$LOADER"
echo "usage rc: $? elapsed: $(( $(date +%s) - start ))s"
echo '== static busybox echo through loader =='
start=$(date +%s)
run_limited 45 /usr/bin/dotnet "$LOADER" "$BB" echo CUSTOM_LINUX_TOOL_OK
echo "echo rc: $? elapsed: $(( $(date +%s) - start ))s"
echo '== static busybox sh, builtins only =='
start=$(date +%s)
run_limited 45 /usr/bin/dotnet "$LOADER" "$BB" sh -c 'echo CUSTOM_SHELL_OK; n=42; echo n=$n; echo argv1=$1' sh ARG_ONE
echo "sh rc: $? elapsed: $(( $(date +%s) - start ))s"
echo '== exit-code fidelity =='
start=$(date +%s)
run_limited 45 /usr/bin/dotnet "$LOADER" "$BB" false
echo "false rc: $? elapsed: $(( $(date +%s) - start ))s"
true
