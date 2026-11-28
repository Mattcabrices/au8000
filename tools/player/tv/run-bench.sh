#!/bin/sh
# Read-only decode benchmark on TV sample media. No display or audio output.
set -u
WORK=/tmp/au8000-avbench
mkdir -p "$WORK"
curl -fsS --max-time 60 '__ARTIFACT_URL__' -o "$WORK/avbench" || exit 10
echo '__ARTIFACT_SHA256__  '"$WORK/avbench" | sha256sum -c - || exit 11
LOADER=/opt/usr/local/au8000/releases/0.16-7b7d20dde3dd/runtime/elf-run.dll
[ -f "$LOADER" ] || LOADER=/opt/usr/local/au8000/releases/0.3-90f8c9983032/runtime/elf-run.dll
echo "loader=$LOADER"; sha256sum "$LOADER"
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
grep MemAvailable /proc/meminfo
bench() {
  echo "##### $*"
  /usr/bin/dotnet "$LOADER" "$WORK/avbench" "$@" &
  pid=$!
  ( sleep 40; kill -9 "$pid" 2>/dev/null ) </dev/null >/dev/null 2>&1 &
  wd=$!
  wait "$pid"; echo "exit=$?"
  kill "$wd" 2>/dev/null; wait "$wd" 2>/dev/null
}
for f in "/opt/usr/apps/com.samsung.tv.tvplus/shared/res/assets/images/splash-screen/SplashScreen-2026.mp4" "/usr/apps/com.samsung.tv.theme-resource/shared/res/com.samsung.TVDeviceCare/Motion/Device care status.mp4"; do
  ls -l "$f"
  bench "$f" 15 4 1
  bench "$f" 15 4 0
done
bench /usr/local/BM/EW/resource/encoder/ref.264 15 4 1 0 h264
bench /opt/data/demo_movie/AU_220331.mp4 8 4 1
rm -rf "$WORK"
