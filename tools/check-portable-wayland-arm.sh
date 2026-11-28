#!/bin/sh
set -eu
SDK=/var/tmp/au8000-development-sdk
install -D -m 755 "${1:-/mnt/c/AU8000/local/independent-os/arm-tvui}" "$SDK/usr/local/bin/au8000-ui-arm"
install -d -m 700 "$SDK/run/au8000-wayland-arm"
cat > "$SDK/usr/local/bin/au8000-wayland-arm-check" <<'CLIENT'
#!/bin/sh
/usr/bin/qemu-arm /usr/local/bin/au8000-ui-arm --app system --max-seconds 5
result=$?
printf '%s\n' "$result" > /tmp/au8000-ui-arm.exit
exit "$result"
CLIENT
chmod 755 "$SDK/usr/local/bin/au8000-wayland-arm-check"
printf 'not-run\n' > "$SDK/tmp/au8000-ui-arm.exit"
result=0
timeout -s KILL 30 chroot "$SDK" /usr/bin/env XDG_RUNTIME_DIR=/run/au8000-wayland-arm WAYLAND_DISPLAY=wayland-0 \
  /usr/bin/weston --backend=headless --renderer=pixman --shell=kiosk-shell.so \
  --width=1920 --height=1080 --socket=wayland-0 --idle-time=0 --no-config \
  --log=/tmp/au8000-weston-arm.log -- /usr/local/bin/au8000-wayland-arm-check || result=$?
cp "$SDK/tmp/au8000-weston-arm.log" /mnt/c/AU8000/local/portable-platform/weston-arm.log
cp "$SDK/tmp/au8000-ui-arm.exit" /mnt/c/AU8000/local/portable-platform/ui-arm.exit
[ "$result" = 0 ]
[ "$(cat "$SDK/tmp/au8000-ui-arm.exit")" = 0 ]
