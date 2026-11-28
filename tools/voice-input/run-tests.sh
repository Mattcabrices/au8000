#!/bin/sh
# Build host + ARM32 and run the offline suite. Logs land in local/voice-input/.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=$ROOT/local/voice-input
mkdir -p "$OUT"

sh "$HERE/build.sh" x86_64-linux-musl "$OUT/host" >"$OUT/build-host.log" 2>&1
cat "$OUT/build-host.log"
if ! VOICE_INPUT="$OUT/host/voice-input" python3 "$HERE/tests/test_voice.py" -v \
        >"$OUT/tests-host.log" 2>&1; then
    cat "$OUT/tests-host.log"
    exit 1
fi
cat "$OUT/tests-host.log"

sh "$HERE/build.sh" arm-linux-musleabihf "$OUT/arm" >"$OUT/build-arm.log" 2>&1
cat "$OUT/build-arm.log"
if command -v qemu-arm-static >/dev/null 2>&1; then
    cat >"$OUT/qemu-wrap.sh" <<EOF
#!/bin/sh
exec qemu-arm-static "$OUT/arm/voice-input" "\$@"
EOF
    chmod +x "$OUT/qemu-wrap.sh"
    if ! VOICE_INPUT="$OUT/qemu-wrap.sh" python3 "$HERE/tests/test_voice.py" -v \
            >"$OUT/tests-arm.log" 2>&1; then
        cat "$OUT/tests-arm.log"
        exit 1
    fi
    cat "$OUT/tests-arm.log"
else
    echo "qemu-arm-static not found; ARM suite skipped" >"$OUT/tests-arm.log"
fi
