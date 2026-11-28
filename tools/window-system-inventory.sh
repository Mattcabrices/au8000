#!/bin/sh
echo '== Window protocol libraries =='
find /usr/lib /lib -maxdepth 2 -type f \( -iname '*wayland*' -o -iname '*tizen*extension*' -o -iname '*ecore*wl*' -o -iname '*ws*shell*' \) 2>/dev/null
echo '== Compositor status =='
ps -eo pid,ppid,rss,comm | grep -E 'enlightenment|tv-viewer|Sampwn|wrt-loader'
echo '== Available inspection tools =='
for tool in strings nm readelf objdump gdb python python3; do command -v "$tool" || true; done
echo '== Shared-memory devices =='
ls -ld /dev/shm /run/wayland-0
true
