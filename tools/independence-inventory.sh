#!/bin/sh
# Read-only hardware dependencies; no firmware, boot or service changes.
echo '== CPU architecture =='
uname -srm
sed -n '/^Processor/p; /^model name/p; /^CPU architecture/p; /^Features/p' /proc/cpuinfo
echo '== Kernel graphics and network options =='
if [ -r /proc/config.gz ]; then
  zcat /proc/config.gz | grep -E 'CONFIG_(DRM|FB|FRAMEBUFFER|VT|INPUT_EVDEV|USB|CFG80211|MAC80211|WLAN|DEVTMPFS|BLK_DEV_INITRD|MODULES|SECURITY_SMACK|SECURITY_SELINUX|SECURITY_TOMOYO|KEXEC|OF)=' || true
fi
echo '== Display devices =='
ls -l /dev/fb* /dev/dri/* /dev/mali* 2>/dev/null || true
for f in /sys/class/drm/*/status /sys/class/graphics/fb*/name; do
  [ ! -r "$f" ] || { echo "$f"; cat "$f"; }
done
echo '== Network device driver =='
readlink -f /sys/class/net/wlan0/device
readlink -f /sys/class/net/wlan0/device/driver
for f in /sys/class/net/wlan0/device/uevent /sys/class/net/wlan0/device/modalias; do
  [ ! -r "$f" ] || { echo "$f"; cat "$f"; }
done
echo '== USB interface driver identities (no serial numbers) =='
for f in /sys/bus/usb/devices/*:*/driver; do
  [ ! -L "$f" ] || { echo "$f"; readlink -f "$f"; }
done
echo '== Loaded kernel module names =='
if [ -r /proc/modules ]; then cut -d ' ' -f 1 /proc/modules; fi
echo '== Boot directory entries =='
ls -l /boot 2>/dev/null || true
echo '== Essential service dependencies =='
for unit in connman.service pulseaudio.service source-service.service sdbd.service; do
  echo "$unit: $(systemctl is-active "$unit")"
done
true
