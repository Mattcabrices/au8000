#!/bin/sh
# Read-only recovery-path research. Inspects update/bootmode units, factory and
# systemrw contents, boot logs and boot0 strings. No service/update/boot command
# is executed; no writes.
set -u
echo "== kernel cmdline =="
cat /proc/cmdline
echo "== bootmode / update units =="
for u in bootmode.target bootmode-graphical.service bootmode-swu-standalone.service bootmode-system-update.service; do
  echo "--- $u"
  systemctl cat "$u" 2>&1 | head -80
  echo "active: $(systemctl is-active "$u" 2>&1)"
done
echo "== update/recovery binaries and files =="
ls -l /usr/bin /usr/sbin 2>/dev/null | grep -iE 'swu|update|recovery|firmware|bootmode' | head -40
find /usr/share /usr/lib /etc -maxdepth 3 \( -iname '*recovery*' -o -iname '*swu*' -o -iname '*bootmode*' \) 2>/dev/null | head -40
echo "== factory_peq =="
ls -la /factory_peq 2>/dev/null | head -30
echo "== systemrw =="
ls -la /mnt/systemrw 2>/dev/null | head -30
echo "== journal bootmode/update lines =="
journalctl -b --no-pager 2>/dev/null | grep -iE 'bootmode|swu|software update|recovery' | tail -40
echo "== boot0/boot1 hashes =="
sha256sum /dev/mmcblk0boot0 /dev/mmcblk0boot1 2>&1
echo "== boot0 printable runs (full 4M) =="
dd if=/dev/mmcblk0boot0 bs=4096 2>/dev/null | grep -aoE '[[:print:]]{8,}' | head -60
echo "== boot1 printable runs (full 4M) =="
dd if=/dev/mmcblk0boot1 bs=4096 2>/dev/null | grep -aoE '[[:print:]]{8,}' | head -20
true
