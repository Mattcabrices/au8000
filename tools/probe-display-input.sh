#!/bin/sh
# Read-only inventory of display, input and audio interfaces visible to custom code.
set -u
echo '== identity =='
id
echo '== graphics devices =='
ls -l /dev/dri 2>&1
ls -l /dev/mali0 /dev/fb0 /dev/fb1 2>&1
echo '== input devices =='
ls -l /dev/input 2>&1
echo '== sound devices =='
ls -l /dev/snd 2>&1
cat /proc/asound/cards 2>&1
echo '== compositor process =='
ps -eo pid,ppid,user,comm | grep -iE 'enlighten|wayland|wrt-loader' | head -10
echo '== wayland / runtime sockets =='
ls -ld /run/user/* 2>&1
ls -l /run/wayland* /tmp/wayland* /run/user/*/wayland* 2>&1
echo '== environment of compositor (display vars only) =='
for p in $(ps -eo pid,comm | grep -i enlighten | awk '{print $1}' | head -1); do
  tr '\0' '\n' < "/proc/$p/environ" 2>/dev/null | grep -iE 'WAYLAND|DISPLAY|XDG_RUNTIME' | head -10
done
echo '== environment of a TV app =='
for p in $(ps -eo pid,comm | grep -i 'wrt-loader' | awk '{print $1}' | head -1); do
  tr '\0' '\n' < "/proc/$p/environ" 2>/dev/null | grep -iE 'WAYLAND|DISPLAY|XDG_RUNTIME|ELM' | head -10
done
echo '== tizen private device nodes =='
ls -l /dev/tizen* /dev/video* 2>&1 | head -15
true
