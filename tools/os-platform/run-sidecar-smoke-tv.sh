#!/bin/sh
# Only private processes and /tmp files. No UI/service/kernel changes.
set -eu
BASE=/opt/usr/local/au8000/releases/0.16-7b7d20dde3dd
LOADER="$BASE/runtime/elf-run.dll"
echo "e0ccf81720d49b0b52157c5a8453b187613b78336a429f172896c5d5a0acc046  $LOADER" | sha256sum -c -
D=$(mktemp -d /tmp/au8000-sidecar.XXXXXX)
case "$D" in /tmp/au8000-sidecar.*) ;; *) exit 2;; esac
cleanup() {
    rm -f "$D"/au-init "$D"/au-demo "$D"/sidecar-fixture "$D"/sidecar-smoke          "$D"/SHA256SUMS "$D"/bundle.tar "$D"/results.tar          "$D"/*.conf "$D"/*.ids "$D"/*.log
    if rmdir "$D"; then echo SIDECAR_TEMP_REMOVED; else echo SIDECAR_TEMP_LEFT; fi
}
trap cleanup EXIT
umask 077
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$D/bundle.tar"
echo "__ARTIFACT_SHA256__  $D/bundle.tar" | sha256sum -c -
tar -xf "$D/bundle.tar" -C "$D"
(cd "$D" && sha256sum -c SHA256SUMS)
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
export AU8000_LOADER="$LOADER"
echo SIDECAR_KERNEL
uname -sr
rc=0
/usr/bin/dotnet "$LOADER" "$D/sidecar-smoke" "$D" /usr/bin/dotnet "$LOADER"      "$D/au-init" "$D/sidecar-fixture" "$D/au-demo" || rc=$?
echo "SIDECAR_CONTROLLER_EXIT=$rc"
(cd "$D" && tar -cf results.tar ./*.conf ./*.ids ./*.log)
echo SIDECAR_RESULTS_BEGIN
base64 "$D/results.tar"
echo SIDECAR_RESULTS_END
exit "$rc"
