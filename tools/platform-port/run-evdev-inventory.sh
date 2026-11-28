#!/bin/sh
# Passive evdev inventory and consumer map. No EVIOCGRAB, no key injection.
set -u
REL=/opt/usr/local/au8000/releases/0.6-1519af9ab649
LOADER="$REL/runtime/elf-run.dll"
test -f "$LOADER" || { echo "loader missing: $LOADER"; exit 2; }
WORK=/tmp/au8000-evdev
rm -rf "$WORK"
mkdir -p "$WORK" || exit 3
curl -fsS --max-time 30 '__ARTIFACT_URL__' -o "$WORK/evdev" || exit 4
echo '__ARTIFACT_SHA256__  /tmp/au8000-evdev/evdev' | sha256sum -c - || exit 5
chmod 755 "$WORK/evdev"

echo '== event/lirc consumers =='
for f in /proc/[0-9]*/fd/*; do
  t=$(readlink "$f" 2>/dev/null) || continue
  case "$t" in
    /dev/input/event*|/dev/lirc*)
      p=${f#/proc/}; p=${p%%/*}
      printf '%s pid=%s comm=%s\n' "$t" "$p" "$(cat /proc/$p/comm 2>/dev/null)"
      ;;
  esac
done | sort -u | head -40

export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
/usr/bin/dotnet "$LOADER" "$WORK/evdev" --capture 8 &
pid=$!
( sleep 30; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
watchdog=$!
wait "$pid"
rc=$?
kill "$watchdog" 2>/dev/null
wait "$watchdog" 2>/dev/null
echo "evdev rc: $rc"
true
