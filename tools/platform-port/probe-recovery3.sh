#!/bin/sh
# Read-only recovery-path research, part 3: factory USB upgrade target, SWU
# verifier messages and systemrw update state. Temporary /tmp scan files are
# removed at the end; no update/flag/service command is executed.
set -u
echo "== update units =="
for u in swu-factory-usb-upgrade.target swu-standalone.service swu-service.service fw-update-service.service swu-verifier-tv.service swu-auto-upgrade.service vdsystem-update-manager.service; do
  echo "--- $u"
  systemctl cat "$u" 2>&1 | head -100
done
echo "== systemrw SWU state =="
ls -la /mnt/systemrw/org.tizen.tv.swu 2>/dev/null
find /mnt/systemrw/org.tizen.tv.swu -maxdepth 2 2>/dev/null | head -40
echo "== factory USB references =="
grep -R "factory-usb\|factory_usb\|USB_UPGRADE\|usb_upgrade" /usr/lib/systemd/system /etc 2>/dev/null | head -20
echo "== verifier strings =="
grep -aoE '[[:print:]]{8,}' /usr/bin/SWUVerifierTV > /tmp/au8-swuver.txt 2>/dev/null
grep -iE 'rsa|signature|verify|verification|usb|factory|recovery|firmware|upgrade|failed|success' /tmp/au8-swuver.txt | head -80
echo "== standalone strings =="
grep -aoE '[[:print:]]{8,}' /usr/bin/SWUStandalone > /tmp/au8-swust.txt 2>/dev/null
grep -iE 'usb|factory|recovery|verify|signature|upgrade|image|mount' /tmp/au8-swust.txt | head -60
rm -f /tmp/au8-swuver.txt /tmp/au8-swust.txt
true
