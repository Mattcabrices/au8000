#!/bin/sh
echo '== Source service definition =='
systemctl cat source-service.service
echo '== Source bus activation =='
for f in /usr/share/dbus-1/system-services/*smsource* /usr/share/dbus-1/services/*smsource*; do [ ! -f "$f" ] || cat "$f"; done
echo '== Source and launch tools =='
for tool in busctl dbus-send gdbus app_launcher vd_appcommon launch_app sqlite3; do command -v "$tool" || true; done
echo '== Source service executable =='
command -v source-service || true
echo '== Source-related installed apps (names only) =='
find /usr/apps /opt/usr/apps -maxdepth 1 -type d 2>/dev/null | grep -Ei 'source|input|hdmi'
echo '== Optional services after trials =='
for unit in adagent-service.service media-analytics-service.service kpi-logging.service contents-recognition-service.service; do echo "$unit: $(systemctl is-active "$unit")"; done
true
