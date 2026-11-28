#!/bin/sh
set -eu
WORK=/tmp/au8000-terminal-test
mkdir -p "$WORK"
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/term-test"
echo '__ARTIFACT_SHA256__  '"$WORK/term-test" | sha256sum -c -
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
/usr/bin/dotnet /opt/usr/local/au8000/releases/0.2-d7e14ac2d6f5/runtime/elf-run.dll "$WORK/term-test"
