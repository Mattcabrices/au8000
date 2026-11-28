#!/bin/sh
# Streaming bridge: build and test a patched private copy of the UI (Arch WSL).
# Usage: sh tools/media-bridge/run-tests.sh [--suites]   (--suites also re-runs
# the component, Wayland and app-control suites on the patched copy).
# Exit: 0 all pass; 1 test failure; 2 build/patch error. Logs: local/media-bridge/<run>/
set -u
R=/mnt/c/AU8000
Z=$R/local/toolchains/zig-0.17.1/zig
RUN=$(date -u +%Y%m%dT%H%M%SZ)
OUT=$R/local/media-bridge/$RUN
T=$(mktemp -d /tmp/au8000-mb-XXXXXX)
trap 'rm -rf "$T"' EXIT
mkdir -p "$OUT/preview"
cp -r $R/tools "$T/tools"; find "$T/tools" -name __pycache__ -type d -prune -exec rm -rf {} +
cd "$T"
sha256sum tools/tvui-prototype.c tools/tvui-apps.h tools/app-control/appctl-tvui.h tools/media-bridge/tvui-streaming.h tools/media-bridge/streaming-integration.patch > "$OUT/source-sha256.txt"
before=$(sha256sum tools/tvui-apps.h | cut -c1-64)
patch -p1 --binary --no-backup-if-mismatch -i tools/media-bridge/streaming-integration.patch > "$OUT/patch.log" 2>&1 || { echo PATCH_FAIL; cat "$OUT/patch.log"; exit 2; }
[ "$(sha256sum tools/tvui-apps.h | cut -c1-64)" != "$before" ] || { echo "PATCH_FAIL (no change)"; exit 2; }
sha256sum tools/tvui-apps.h tools/app-control/appctl-tvui.h >> "$OUT/source-sha256.txt"

# Fake app_launcher: -l prints a listing in the real format; -s logs the app ID.
cat > "$T/app_launcher" <<'FAKE'
#!/bin/sh
case "$3" in
  -l) case "${FAKE_LIST_MODE:-normal}" in
        fail) exit 1 ;;
        hang) exec sleep 30 ;;
        big) i=0; while [ $i -lt 4000 ]; do printf "\t'Filler %d'\t 'filler.app%d'\n" $i $i; i=$((i+1)); done; cat "$FAKE_LIST" ;;
        *) cat "$FAKE_LIST" ;;
      esac ;;
  -s) [ -n "${FAKE_START_DELAY:-}" ] && sleep "$FAKE_START_DELAY"
      echo "$4" >> "$GF_LAUNCH_LOG"; exit "${FAKE_START_RC:-0}" ;;
esac
FAKE
chmod 755 "$T/app_launcher"
printf "Application List for user 5001\n\t'Netflix'\t 'org.tizen.netflix-app'\n\t'Youtube'\t 'com.samsung.tv.cobalt-yt'\n\t'Gallery'\t 'com.samsung.tv.gallery'\n\t'Plex - Free Movies'\t 'kIciSQlYEM.plex'\n\t'Tubi'\t '3KA0pm7a7V.TubiTV'\n" > "$T/list.txt"

rc=0
build() { name=$1; shift; "$@" -o "$OUT/$name" > "$OUT/build-$name.log" 2>&1 && echo "BUILD $name ok" || { echo "BUILD $name FAILED"; tail -15 "$OUT/build-$name.log"; rc=2; }; }
build test-ubsan $Z cc -target x86_64-linux-musl -static -O1 -Wall -UNDEBUG -fsanitize=undefined -fsanitize-trap=undefined tools/media-bridge/test-streaming.c
build test-asan gcc -O1 -g -Wall -UNDEBUG -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined tools/media-bridge/test-streaming.c -lm
build tvui-armv7 $Z cc -target arm-linux-musleabihf -static -O2 -Wall -UNDEBUG tools/tvui-prototype.c
build tvui-host $Z cc -target x86_64-linux-musl -static -O1 -Wall -UNDEBUG tools/tvui-prototype.c
[ $rc = 0 ] || exit 2
for b in test-ubsan test-asan; do
  env AU8000_APP_LAUNCHER="$T/app_launcher" FAKE_LIST="$T/list.txt" GF_LAUNCH_LOG="$T/launch.log" \
      ASAN_OPTIONS=detect_leaks=1 timeout 120 "$OUT/$b" "$OUT/preview" > "$OUT/$b.log" 2>&1
  r=$?; echo "TEST $b exit=$r $(grep -c '^CASE .* PASS' "$OUT/$b.log")/$(grep -c '^CASE ' "$OUT/$b.log") pass"
  grep '^CASE .* FAIL' "$OUT/$b.log"; grep -E 'AddressSanitizer|runtime error' "$OUT/$b.log" && r=1
  [ $r = 0 ] || rc=1
done
python3 - "$OUT/preview" <<'PY'
import importlib.util, os, sys
spec = importlib.util.spec_from_file_location("mp", "/mnt/c/AU8000/tools/preview/make-preview.py")
mp = importlib.util.module_from_spec(spec); sys.dont_write_bytecode = True; spec.loader.exec_module(mp)
d = sys.argv[1]
for f in sorted(os.listdir(d)):
    if f.endswith(".ppm"):
        mp.ppm_to_png(os.path.join(d, f), os.path.join(d, f[:-4] + ".png")); os.remove(os.path.join(d, f))
print("PREVIEWS", " ".join(sorted(os.listdir(d))))
PY
if [ "${1:-}" = "--suites" ]; then
  echo "##### components"; timeout 900 python3 $R/tools/tests/run-components.py --config zig --tools "$T/tools" 2>&1 | tail -1
  echo "##### wayland strict"; timeout 900 python3 $R/tools/tests/wayland/run-wayland-tests.py --strict --source "$T/tools" 2>&1 | tail -1
  echo "##### app-control"; timeout 900 python3 $R/tools/app-control/test_appctl.py --build zig --tools "$T/tools" 2>&1 | tail -1
fi
echo "RESULT exit=$rc logs=local/media-bridge/$RUN"
exit $rc
