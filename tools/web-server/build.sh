#!/bin/sh
# Build auweb for the PC (host tests) and the TV (ARM), then run host tests.
# Run from Windows:  wsl.exe -d archlinux -- sh /mnt/c/AU8000/tools/web-server/build.sh
set -eu
HERE=/mnt/c/AU8000/tools/web-server
OUT=/mnt/c/AU8000/local/web-server
ZIG=/mnt/c/AU8000/local/toolchains/zig-0.17.1/zig
export ZIG_GLOBAL_CACHE_DIR=/mnt/c/AU8000/local/build/zig-cache-auweb ZIG_LOCAL_CACHE_DIR=/mnt/c/AU8000/local/build/zig-cache-auweb
mkdir -p "$OUT"
gcc -O2 -Wall -Wextra -static -o "$OUT/auweb-host" "$HERE/auweb.c"
"$ZIG" cc -target arm-linux-musleabihf -mcpu=cortex_a72 -O2 -static -s -o "$OUT/auweb-arm" "$HERE/auweb.c"

# Host tests on a scratch copy of the site.
T=$(mktemp -d); P=18099
cp -r "$HERE/site" "$T/site"; echo secret > "$T/site/.hidden"; echo outside > "$T/outside.txt"
ln -s ../outside.txt "$T/site/link.txt"
"$OUT/auweb-host" --root "$T/site" --port $P --bind 127.0.0.1 >"$T/log" 2>&1 & PID=$!
trap 'kill $PID 2>/dev/null; rm -rf "$T"' EXIT
sleep 0.5
pass=0; fail=0
check() { if [ "$2" = "$3" ]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL $1: got '$2' want '$3'"; fi; }
code() { curl -s -o /dev/null -w '%{http_code}' --path-as-is "$@"; }
U=http://127.0.0.1:$P
check "GET /"            "$(code $U/)" 200
check "GET index"        "$(code $U/index.html)" 200
check "GET photo"        "$(code $U/me.jpg)" 200
check "HEAD /"           "$(code -I $U/)" 200
check "missing"          "$(code $U/nope.html)" 404
check "dotdot"           "$(code $U/../outside.txt)" 400
check "dotfile"          "$(code $U/.hidden)" 404
check "symlink"          "$(code $U/link.txt)" 404
check "POST"             "$(code -X POST $U/)" 405
check "body matches"     "$(curl -s $U/ | sha256sum | cut -c1-64)" "$(sha256sum "$HERE/site/index.html" | cut -c1-64)"
H=$(curl -sI $U/)
check "CSP analytics"    "$(echo "$H" | grep -c 'script-src .self. https://static.cloudflareinsights.com')" 1
check "CSP connect"      "$(echo "$H" | grep -c 'connect-src .self. https://cloudflareinsights.com')" 1
check "nosniff"          "$(echo "$H" | grep -ci 'X-Content-Type-Options: nosniff')" 1
check "jpeg type"        "$(curl -sI $U/me.jpg | grep -ci 'Content-Type: image/jpeg')" 1
check "version"          "$("$OUT/auweb-host" --version)" "auweb 0.1.1"
echo "host tests: $pass passed, $fail failed"
sha256sum "$OUT/auweb-arm"
[ "$fail" = 0 ]
