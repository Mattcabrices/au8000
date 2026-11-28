#!/bin/sh
set -eu
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
for release in 0.5-cd07790052cf 0.4-1e1d1f4f0a1f; do
    base=/opt/usr/local/au8000/releases/$release
    echo "== VERIFY_RELEASE $release =="
    (cd "$base" && sha256sum -c SHA256SUMS)
    /usr/bin/dotnet "$base/runtime/elf-run.dll" "$base/bin/busybox.static" uname -sr
    echo "RELEASE_AVAILABLE=$release"
done
for unit in connman.service pulseaudio.service source-service.service sdbd.service; do
    state=$(systemctl is-active "$unit" || true)
    echo "$unit=$state"
    [ "$state" = active ]
done
echo 'OVERNIGHT_RELEASE_VERIFIED'
