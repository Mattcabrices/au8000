#!/bin/sh
# Read-only recovery-path research, part 2. No flags created, no update run.
set -u
echo "== update flags =="
ls -ld /system_update /run/.standalone /mnt/backup /mnt/backup/OS_UPGRADE_FLAG 2>&1
echo "== SWUStandalone.sh =="
sed -n '1,200p' /usr/bin/SWUStandalone.sh 2>/dev/null
echo "== preview-updater.sh =="
sed -n '1,100p' /usr/bin/preview-updater.sh 2>/dev/null
echo "== update targets =="
for u in swu-standalone.target system-update.target; do
  echo "--- $u"
  systemctl cat "$u" 2>&1 | head -80
done
echo "== update/recovery units =="
ls /usr/lib/systemd/system 2>/dev/null | grep -iE 'swu|update|recovery' | head -50
echo "== factory_peq / systemrw / backup =="
ls -la /factory_peq 2>/dev/null | head -30
ls -la /mnt/systemrw 2>/dev/null | head -30
ls -la /mnt/backup 2>/dev/null | head -30
echo "== journal bootmode/update =="
journalctl -b --no-pager 2>/dev/null | grep -iE 'bootmode|swu|software update|recovery|system_update' | tail -60
echo "== boot0/boot1 hashes =="
sha256sum /dev/mmcblk0boot0 /dev/mmcblk0boot1 2>&1
echo "== boot0 printable runs =="
dd if=/dev/mmcblk0boot0 bs=4096 2>/dev/null | grep -aoE '[[:print:]]{8,}' | head -60
echo "== boot1 printable runs =="
dd if=/dev/mmcblk0boot1 bs=4096 2>/dev/null | grep -aoE '[[:print:]]{8,}' | head -20
echo "== SWUVerifierTV interesting strings =="
grep -aoE '[[:print:]]{8,}' /usr/bin/SWUVerifierTV 2>/dev/null | grep -iE 'signature|verify|recovery|usb|firmware|image|fail|success|version' | head -50
true
