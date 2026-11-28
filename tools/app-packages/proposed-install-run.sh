#!/bin/sh
# PROPOSED remote script for primary review. NOT executed by Agent A; no device was contacted.
# Intended use (primary, after host-side verify):
#   python tools/app-packages/au_pkg.py verify local/app-packages/<id>-<ver>.tar
#   python tools/tv-exec.py --label pkg-<id> --artifact local/app-packages/<id>-<ver>.tar \
#       --script tools/app-packages/proposed-install-run.sh --command-timeout 60
# after replacing PKG_ID / PKG_VER / ENTRY_SHA256 below (tv-exec substitutes __ARTIFACT_URL__ and
# __ARTIFACT_SHA256__). Reversible: everything lives under one private staging directory that the
# uninstall line removes. No hooks run; nothing outside $BASE is written.
set -eu
PKG_ID=REPLACE_ID
PKG_VER=REPLACE_VER
ENTRY_SHA256=REPLACE_ENTRY_SHA256
BASE="${AU_PKG_BASE:-/tmp/au-pkgs}"          # primary: substitute the established writable app dir
DEST="$BASE/$PKG_ID-$PKG_VER"
case "$PKG_ID$PKG_VER" in *[!a-z0-9.+~-]*) echo "bad id/version"; exit 2;; esac
[ -e "$DEST" ] && { echo "already staged: $DEST (remove first: rm -rf '$DEST')"; exit 3; }
mkdir -p "$BASE"
TMP="$(mktemp -d "$BASE/.stage.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT
wget -q -O "$TMP/pkg.tar" "__ARTIFACT_URL__" || curl -fsS -o "$TMP/pkg.tar" "__ARTIFACT_URL__"
echo "__ARTIFACT_SHA256__  $TMP/pkg.tar" | sha256sum -c -
# List first: refuse anything outside the single expected root (verify already checked this host-side).
tar -tf "$TMP/pkg.tar" | while read -r p; do
  case "$p" in "$PKG_ID-$PKG_VER"/*|"$PKG_ID-$PKG_VER/") ;; *) echo "unexpected member $p"; exit 4;; esac
  case "$p" in *..*) echo "unsafe member $p"; exit 4;; esac
done
tar -xf "$TMP/pkg.tar" -C "$TMP" --no-same-owner
( cd "$TMP/$PKG_ID-$PKG_VER" && sha256sum -c SHA256SUMS )
echo "$ENTRY_SHA256  $TMP/$PKG_ID-$PKG_VER/bin/$PKG_ID" | sha256sum -c -
mv "$TMP/$PKG_ID-$PKG_VER" "$DEST"
echo "staged $DEST"
# RUN: through the existing hash-pinned managed launcher only (primary fills in the established
# invocation; ordinary unsigned exec is NOT assumed to work):
#   <managed-launcher> "$DEST/bin/$PKG_ID" <args>     # pin = ENTRY_SHA256
# UNINSTALL / ROLLBACK:
#   rm -rf "$DEST"
