#!/bin/sh
# Read-only inventory. Run inside an already-authorized TV shell.
# If unsigned scripts are blocked, do not assume this file can execute.
# Output omits environment variables, serial numbers and account stores.

printf '\n== Identity and kernel ==\n'
id
uname -srm
printf '\n== CPU features ==\n'
if [ -r /proc/cpuinfo ]; then
    sed -n '/^Processor/p; /^model name/p; /^CPU architecture/p; /^Features/p' /proc/cpuinfo
fi
printf '\n== Memory ==\n'
if [ -r /proc/meminfo ]; then
    sed -n '/^MemTotal:/p; /^MemAvailable:/p; /^SwapTotal:/p' /proc/meminfo
fi
printf '\n== Filesystem space and mounts ==\n'
df -k
cat /proc/mounts
printf '\n== Available tools ==\n'
for tool in sh bash busybox chroot unshare mount tar file readelf getcap dotnet; do
    command -v "$tool" || :
done
printf '\n== Startup service status ==\n'
curl -fsS --max-time 5 http://127.0.0.1:2324/status
printf '\n== Running service units ==\n'
systemctl list-units --type=service --state=running --no-pager --plain
printf '\n== Processes by resident memory (names only) ==\n'
ps -eo pid,ppid,user,rss,pcpu,comm --sort=-rss
printf '\n== Kernel features and namespaces ==\n'
ls -l /proc/self/ns
if [ -r /proc/config.gz ]; then
    zcat /proc/config.gz | sed -n '/CONFIG_NAMESPACES/p; /CONFIG_.*_NS=/p; /CONFIG_CGROUP/p; /CONFIG_SECCOMP/p; /CONFIG_DEVTMPFS/p; /CONFIG_OVERLAY_FS/p; /CONFIG_SECURITY_SMACK/p'
fi
printf '\n== Candidate writable storage ==\n'
ls -ld /opt/usr /opt/usr/home /mnt /dtv/usb /tmp /var/tmp 2>/dev/null
printf '\n== Graphics and input node listing ==\n'
ls -l /dev/dri /dev/input /dev/snd /dev/fb* /dev/mali* 2>/dev/null
true
printf '\n== Shell ABI (if inspection tools exist) ==\n'
if command -v file >/dev/null 2>&1; then file -L /bin/sh; fi
if command -v readelf >/dev/null 2>&1; then readelf -h /bin/sh; fi
printf '\n== Graphics, sound and input device nodes ==\n'
for node in /dev/dri /dev/fb0 /dev/mali0 /dev/snd /dev/input; do
    if [ -e "$node" ]; then ls -ld "$node"; fi
done
