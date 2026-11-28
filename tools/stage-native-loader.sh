#!/bin/sh
set -eu
ROOT=/tmp/au8000-native-probe
mkdir -p "$ROOT"
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$ROOT/bundle.tar"
echo '__ARTIFACT_SHA256__  /tmp/au8000-native-probe/bundle.tar' | sha256sum -c -
tar -xf "$ROOT/bundle.tar" -C "$ROOT"
echo NATIVE_LOADER_STAGED
