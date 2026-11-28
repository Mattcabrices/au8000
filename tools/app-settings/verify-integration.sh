#!/bin/sh
# Regenerate the patch from the current live sources, check it against the
# live tree (git apply --check, no modification), check co-application with
# userspace/app-control-integration.patch in a scratch copy, build the patched
# private copy for host and ARM, and exercise --check-config / --config.
set -eu
ROOT=/mnt/c/AU8000
ZIG=$ROOT/local/toolchains/zig-0.17.1/zig
OUT=$ROOT/local/app-settings/build
T="timeout 120"
mkdir -p "$OUT"
cd $ROOT
python3 tools/app-settings/make-integration.py
echo "== git apply --check (live tree, read-only)"
git apply --check -v userspace/app-settings-integration.patch && echo APPLY_CHECK_OK

S=$(mktemp -d /tmp/au8set-co.XXXXXX)
mkdir -p "$S/tools/app-settings" "$S/tools/app-control"
cp tools/tvui-*.c tools/tvui-*.h tools/font8x8_basic.h "$S/tools/"
cp tools/app-settings/settings.h "$S/tools/app-settings/"
[ -d tools/app-control ] && cp -r tools/app-control/. "$S/tools/app-control/" || true
if [ -f userspace/app-control-integration.patch ]; then
  for order in settings-first control-first; do
    rm -rf "$S/o"; mkdir -p "$S/o"; cp -r "$S/tools" "$S/o/"
    ( cd "$S/o" && git init -q . &&
      if [ $order = settings-first ]; then
        git apply $ROOT/userspace/app-settings-integration.patch && git apply $ROOT/userspace/app-control-integration.patch
      else
        git apply $ROOT/userspace/app-control-integration.patch && git apply $ROOT/userspace/app-settings-integration.patch
      fi ) && echo "CO_APPLY_OK $order" || echo "CO_APPLY_FAIL $order"
  done
  if [ -f "$S/o/tools/app-control/appctl-tvui.h" ]; then
    $T $ZIG cc -target x86_64-linux-musl -static -O1 -Wall -UNDEBUG -o "$S/both" "$S/o/tools/tvui-prototype.c" \
      && echo "CO_BUILD_OK (both patches, host)" || echo "CO_BUILD_FAIL"
  else echo "CO_BUILD_SKIPPED (tools/app-control/appctl-tvui.h absent)"; fi
fi
rm -rf "$S"

P=$ROOT/local/app-settings/src/tools
echo "== build patched private copy"
$T $ZIG cc -target x86_64-linux-musl -static -O1 -Wall -UNDEBUG -o "$OUT/tvui-settings-host" "$P/tvui-prototype.c"
$T $ZIG cc -target arm-linux-musleabihf -static -O2 -o "$OUT/tvui-settings-arm" "$P/tvui-prototype.c"
$T $ZIG cc -target x86_64-linux-musl -static -O1 -Wall -UNDEBUG -o "$OUT/tvui-base-host" "$ROOT/local/app-settings/src/base/tools/tvui-prototype.c"

D=$(mktemp -d /tmp/au8set-int.XXXXXX)
printf 'schema_version = 1\ntimezone = UTC0\nclock = 24h\ninitial_app = files\nfiles_start_dir = /tmp\nmax_seconds = 5\n' > "$D/good.conf"
printf 'schema_version = 1\nmax_seconds = 500\n' > "$D/bad.conf"
printf 'schema_version = 1\ninitial_app = nosuchapp\n' > "$D/badapp.conf"
H=$OUT/tvui-settings-host
echo "== runtime checks (no display: connect fails after config handling)"
$T $H --check-config "$D/good.conf"; echo "rc=$?"
$T $H --check-config "$D/bad.conf" || echo "rc=$? (expected 2)"
$T $H --check-config "$D/badapp.conf" || echo "rc=$? (expected 2)"
ln -s "$D/good.conf" "$D/link.conf"; $T $H --check-config "$D/link.conf" || echo "rc=$? (expected 2, symlink)"
$T $H --config "$D/missing.conf" --path "$D/nosock" || echo "rc=$? (expected 2, missing explicit config)"
$T $H --config "$D/good.conf" --max-seconds 9 --app system --path "$D/nosock" || echo "rc=$? (2 = no compositor, config accepted)"
$T $H --config "$D/good.conf" --path "$D/nosock" || echo "rc=$?"
echo "== default path parity: no --config => same output as unpatched build"
a=$($T $H --path "$D/nosock" 2>&1 || true); b=$($T $OUT/tvui-base-host --path "$D/nosock" 2>&1 || true)
[ "$a" = "$b" ] && echo "DEFAULT_PARITY_OK ($a)" || echo "DEFAULT_PARITY_DIFF [$a] vs [$b]"
a=$($T $H --selftest-apps 2>&1); b=$($T $OUT/tvui-base-host --selftest-apps 2>&1)
[ "$a" = "$b" ] && echo "SELFTEST_PARITY_OK ($a)" || echo "SELFTEST_PARITY_DIFF"
$T $H --max-seconds 0 --path x || echo "rc=$? (expected 2, CLI validation unchanged)"
cat "$D/good.conf" > /dev/null; rm -rf "$D"
file "$OUT/tvui-settings-arm" 2>/dev/null || true
echo "== hashes"
sha256sum tools/app-settings/* userspace/app-settings-integration.patch tools/tvui-prototype.c tools/tvui-apps.h \
  "$P/tvui-prototype.c" "$P/tvui-apps.h" "$OUT"/tvui-settings-host "$OUT"/tvui-settings-arm
