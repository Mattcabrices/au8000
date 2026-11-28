#!/bin/sh
echo '== Execution of a copied stock binary =='
test ! -e /tmp/au8000-exec-probe || exit 2
mkdir /tmp/au8000-exec-probe || exit 2
cp -p /usr/bin/true /tmp/au8000-exec-probe/true
/tmp/au8000-exec-probe/true
echo "copied true exit: $?"
echo '== libc and shell =='
file /lib/ld-linux.so.3 /lib/libc.so.6 /bin/bash
echo '== Mount namespace =='
unshare -m /usr/bin/true
echo "unshare mount exit: $?"
echo '== Candidate service definitions and dependencies =='
for unit in adagent-service.service contents-recognition-service.service media-analytics-service.service canalysis-service.service kpi-logging.service connman-logger.service; do
    echo "=== $unit ==="
    systemctl cat "$unit"
    systemctl show "$unit" -p MainPID -p MemoryCurrent -p RequiredBy -p WantedBy -p PartOf -p BindsTo -p Restart -p FragmentPath
    systemctl list-dependencies --reverse --plain --no-pager "$unit"
done
echo '== User manager and compositor =='
ps -eo pid,ppid,rss,comm --sort=-rss | head -n 28
echo '== Time and kernel feature list =='
date -u
ls /sys/fs/cgroup
echo '== USB mount directories =='
ls -ld /dtv /dtv/usb /mnt/usb* /opt/media /media 2>/dev/null
true
