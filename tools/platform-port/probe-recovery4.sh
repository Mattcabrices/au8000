#!/bin/sh
# Read-only recovery-path research, part 4: how the factory/standalone update
# targets can be selected. No flags created, no update run.
set -u
echo "== default target =="
systemctl get-default 2>&1
readlink -f /etc/systemd/system/default.target 2>&1
echo "== unit references =="
grep -R "swu-factory-usb-upgrade\|swu-standalone\|system_update" /etc/systemd /usr/lib/systemd/system-generators /usr/bin/*.sh 2>/dev/null | head -40
echo "== generators =="
ls /usr/lib/systemd/system-generators /lib/systemd/system-generators 2>/dev/null
echo "== target wants =="
ls -la /etc/systemd/system/swu-factory-usb-upgrade.target.wants /usr/lib/systemd/system/swu-factory-usb-upgrade.target.wants 2>/dev/null
echo "== update config files =="
find /etc /mnt/systemrw/org.tizen.tv.swu -maxdepth 3 2>/dev/null | grep -iE 'swu|update|upgrade|recovery' | head -40
echo "== cmdline =="
cat /proc/cmdline
true
