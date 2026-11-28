#!/bin/sh
# Read-only inventory for a browser bridge and eventual independent browser.
echo '== Browser launch tools =='
command -v app_launcher || true
app_launcher --help-all 2>&1 | head -110
echo '== Browser packages =='
for base in /usr/apps /opt/usr/apps; do
  for d in "$base"/*browser* "$base"/*Browser* "$base"/*webkit*; do
    [ -d "$d" ] || continue
    echo "$d"
    for f in "$d"/tizen-manifest.xml "$d"/info/tizen-manifest.xml "$d"/info/*.xml; do
      [ -f "$f" ] || continue
      echo "$f"
      head -80 "$f"
    done
  done
done
echo '== Browser and graphics libraries (names only) =='
find /usr/lib -maxdepth 2 -type f 2>/dev/null | grep -Ei 'webkit|chromium|ewk|libEGL|libGLES|libgbm' | head -70
echo '== Boot/platform identifiers =='
for f in /proc/device-tree/model /proc/device-tree/compatible /sys/firmware/devicetree/base/model /proc/cmdline; do
  if [ -r "$f" ]; then echo "$f"; tr '\000' '\n' < "$f"; echo; fi
done
echo '== Device-tree and init availability =='
ls -ld /sys/firmware/devicetree/base /proc/device-tree /sbin/init /boot 2>/dev/null || true
echo '== Current UI process =='
ps -eo pid,args | grep -E 'tvui|browser' | head -25
true
