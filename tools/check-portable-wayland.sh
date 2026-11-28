#!/bin/sh
set -eu
SDK=/var/tmp/au8000-development-sdk
install -D -m 755 /mnt/c/AU8000/local/build/tvui-portable-host "$SDK/usr/local/bin/au8000-ui"
install -d -m 700 "$SDK/run/au8000-wayland"
cat > "$SDK/usr/local/bin/au8000-wayland-client-check" <<'CLIENT'
#!/bin/sh
/usr/local/bin/au8000-ui --app system --max-seconds 5
result=$?
printf '%s\n' "$result" > /tmp/au8000-ui-06.exit
exit "$result"
CLIENT
chmod 755 "$SDK/usr/local/bin/au8000-wayland-client-check"
printf 'not-run\n' > "$SDK/tmp/au8000-ui-06.exit"
compositor_result=0
chroot "$SDK" /usr/bin/env XDG_RUNTIME_DIR=/run/au8000-wayland WAYLAND_DISPLAY=wayland-0     /usr/bin/weston --backend=headless --renderer=pixman --shell=kiosk-shell.so     --width=1920 --height=1080 --socket=wayland-0 --idle-time=0 --no-config     --log=/tmp/au8000-weston-06.log -- /usr/local/bin/au8000-wayland-client-check || compositor_result=$?
cp "$SDK/tmp/au8000-weston-06.log" /mnt/c/AU8000/local/portable-platform/weston-06.log
cp "$SDK/tmp/au8000-ui-06.exit" /mnt/c/AU8000/local/portable-platform/ui-06.exit
[ "$compositor_result" = 0 ]
[ "$(cat "$SDK/tmp/au8000-ui-06.exit")" = 0 ]
chroot "$SDK" /sbin/apk info -vv > /mnt/c/AU8000/local/portable-platform/sdk-packages.txt
