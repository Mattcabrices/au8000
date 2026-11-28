#!/bin/sh
set -eu
BASE=/opt/usr/local/au8000
RELEASE=__RELEASE__
[ "$RELEASE" != __RELEASE__ ] || { echo "Use tools/install-userspace.py to select a release"; exit 2; }
FINAL="$BASE/releases/$RELEASE"
STAGING="$BASE/releases/.staging-$RELEASE"
umask 022
mkdir -p "$BASE/releases"
[ ! -e "$STAGING" ] || { echo 'Staging path exists; stop for inspection'; exit 2; }
if [ -d "$FINAL" ]; then
    cd "$FINAL"
    sha256sum -c SHA256SUMS
    echo 'Existing release verified; repeating smoke tests before selection'
else
mkdir "$STAGING"
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$STAGING/bundle.tar"
echo '__ARTIFACT_SHA256__  '"$STAGING/bundle.tar" | sha256sum -c -
tar -xf "$STAGING/bundle.tar" -C "$STAGING"
cd "$STAGING"
sha256sum -c SHA256SUMS
mv "$STAGING" "$FINAL"
fi
echo '== Installed footprint =='
du -sk "$FINAL"
echo '== Bootstrap shell smoke test =='
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
/usr/bin/dotnet "$FINAL/runtime/elf-run.dll" "$FINAL/bin/busybox.static" sh -c 'echo AU8000_USERSPACE_OK; read kernel < /proc/sys/kernel/osrelease; echo "kernel=$kernel"; n=6; echo "shell_arithmetic=$((n*7))"'
echo '== Standalone Linux tool smoke test =='
/usr/bin/dotnet "$FINAL/runtime/elf-run.dll" "$FINAL/bin/busybox.static" uname -sr
echo "== Installed console smoke test =="
/usr/bin/dotnet "$FINAL/runtime/elf-run.dll" "$FINAL/bin/tvui" --selftest-console
echo "== Installed app catalog and Files smoke test =="
/usr/bin/dotnet "$FINAL/runtime/elf-run.dll" "$FINAL/bin/tvui" --selftest-apps
[ -f "$FINAL/manifest.json" ]
echo "INSTALLED_RELEASE=$FINAL"
echo 'No startup service installed'
