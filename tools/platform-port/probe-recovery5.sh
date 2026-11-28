#!/bin/sh
# Read-only recovery-path research, part 5: SWU service/timer state and cache.
set -u
echo "== SWU service states =="
for u in swu-verifier-tv.service swu-service.service swu-auto-upgrade.service fw-update-service.service swu-core-tv.service vdsystem-update-manager.service; do
  echo "$u: $(systemctl is-active "$u" 2>&1)"
done
echo "== SWU timers =="
systemctl list-timers --all 2>/dev/null | grep -iE 'swu|update' | head -20
echo "== SWU cache dir =="
ls -la /mnt/systemrw/org.tizen.tv.swu/data/tv 2>/dev/null
echo "== last search date =="
cat /mnt/systemrw/org.tizen.tv.swu/data/tv/LastSearchingDate 2>/dev/null
echo "== cache index header =="
hexdump -C -n 64 /mnt/systemrw/org.tizen.tv.swu/data/tv/SWUCacheFilesIndex.dat 2>/dev/null
echo "== osupgrade config =="
ls -la /etc/osupgrade 2>/dev/null
head -40 /etc/osupgrade/*.txt 2>/dev/null
true
