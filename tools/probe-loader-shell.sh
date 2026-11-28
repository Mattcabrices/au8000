#!/bin/sh
# Characterize the working native loader path using files staged by probe-native-loader.sh.
# Read-only apart from nothing: no configuration or service changes.
set -u
ROOT=/tmp/au8000-native-probe
LOADER="$ROOT/elf-run.dll"
BB="$ROOT/busybox.static"
test -f "$LOADER" || exit 2
test -f "$BB" || exit 3
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1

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

echo '== busybox applets directly through the loader =='
run_limited 30 /usr/bin/dotnet "$LOADER" "$BB" uname -a
echo "uname rc: $?"
run_limited 30 /usr/bin/dotnet "$LOADER" "$BB" ls -1 /
echo "ls rc: $?"
run_limited 30 /usr/bin/dotnet "$LOADER" "$BB" df -h 2>&1 | head -n 8
echo "df rc: $?"
run_limited 30 /usr/bin/dotnet "$LOADER" "$BB" ps 2>&1 | head -n 6
echo "ps rc: $?"
echo '== shell with external stock commands =='
run_limited 60 /usr/bin/dotnet "$LOADER" "$BB" sh -c 'echo PATH=$PATH; ls / | head -n 5; uname -s; cat /proc/version; echo SHELL_EXTERNALS_DONE'
echo "shell rc: $?"
echo '== exec of a second unsigned staged binary from inside the shell =='
run_limited 60 /usr/bin/dotnet "$LOADER" "$BB" sh -c "$BB echo SHOULD_NOT_RUN"
echo "unsigned-child rc: $?"
true
