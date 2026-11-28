#!/bin/sh
# Package Agent B's static ARM au-system as the real example. Run in Arch WSL:
#   sh /mnt/c/AU8000/tools/app-packages/package-au-system.sh <arm-binary> <version> [source.c ...]
# Writes local/app-packages/release/ twice (a,b) and asserts byte-identical output.
set -eu
R=/mnt/c/AU8000
BIN="$1"; VER="$2"; shift 2
SRCARGS=""
for s in "$@"; do SRCARGS="$SRCARGS --source $s"; done
for d in a b; do
  rm -rf "$R/local/app-packages/release-$d"
  timeout 120 python3 "$R/tools/app-packages/au_pkg.py" build --id au-system --name "AU System Info" \
    --version "$VER" --binary "$BIN" \
    --description "Read-only system summary/processes/network/storage utility (static ARM, by Agent B)" \
    $SRCARGS --compiler-command "zig cc -target arm-linux-musleabihf -static -O2 -Wall -Wextra -Werror -o au-system-armv7 au-system.c" \
    --out-dir "$R/local/app-packages/release-$d"
done
cmp "$R/local/app-packages/release-a/au-system-$VER.tar" "$R/local/app-packages/release-b/au-system-$VER.tar"
echo "rebuild byte-identical"
mkdir -p "$R/local/app-packages/release"
cp "$R/local/app-packages/release-a/"* "$R/local/app-packages/release/"
rm -rf "$R/local/app-packages/release-a" "$R/local/app-packages/release-b"
timeout 60 python3 "$R/tools/app-packages/au_pkg.py" verify "$R/local/app-packages/release/au-system-$VER.tar"
sha256sum "$BIN" "$R/local/app-packages/release/au-system-$VER.tar"
