#!/bin/sh
set -u
ROOT=/tmp/au8000-managed-probe
test ! -e "$ROOT" || exit 2
mkdir "$ROOT" || exit 2
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$ROOT/loader.tar" || exit 3
echo '__ARTIFACT_SHA256__  /tmp/au8000-managed-probe/loader.tar' | sha256sum -c - || exit 4
tar -xf "$ROOT/loader.tar" -C "$ROOT" || exit 5
echo '== Static ARM binary =='
file "$ROOT/busybox.static"
echo '== Managed ELF loader =='
DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 timeout 10 /usr/bin/dotnet "$ROOT/elf-run.dll" "$ROOT/busybox.static" echo CUSTOM_LINUX_TOOL_OK
echo "loader echo exit: $?"
DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 timeout 10 /usr/bin/dotnet "$ROOT/elf-run.dll" "$ROOT/busybox.static" sh -c 'echo CUSTOM_SHELL_OK; pwd; echo kernel:; read kernel < /proc/sys/kernel/osrelease; echo "$kernel"'
echo "loader shell exit: $?"
true
