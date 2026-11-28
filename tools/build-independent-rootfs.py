"""Build a deterministic ARMv7 initramfs for local QEMU virt, never a TV image."""
import gzip
import hashlib
import io
import json
from pathlib import Path
import stat
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'local/independent-os'
OUT.mkdir(parents=True, exist_ok=True)
EPOCH = 1767225600

def digest(data):
    return hashlib.sha256(data).hexdigest()

def wsl(path):
    return '/mnt/' + path.drive[0].lower() + path.as_posix()[2:]

zig = ROOT / 'local/toolchains/zig-0.17.1/zig'
programs = {
    'tvui': ('tools/tvui-prototype.c', []),
    'term-test': ('tools/term-test.c', []),
    'apps-test': ('tools/test-tvui-apps.c', []),
    'term-regress': ('tools/tests/term-regress.c', ['-DSTRICT']),
    'files-regress': ('tools/tests/files-regress.c', ['-DSTRICT']),
    'component-extra': ('tools/tests/component-extra.c', ['-DSTRICT']),
}
entries = {}
def file(name, data, mode=0o644):
    entries[name] = (stat.S_IFREG | mode, data, 0, 0)
def link(name, target):
    entries[name] = (stat.S_IFLNK | 0o777, target.encode(), 0, 0)
def directory(name, mode=0o755):
    entries[name] = (stat.S_IFDIR | mode, b'', 0, 0)
for name in ('bin', 'sbin', 'usr', 'usr/bin', 'usr/share', 'usr/share/au8000',
             'etc', 'proc', 'sys', 'dev', 'dev/pts', 'tmp', 'run', 'root', 'opt', 'opt/tests'):
    directory(name, 0o1777 if name == 'tmp' else 0o755)
entries['dev/console'] = (stat.S_IFCHR | 0o600, b'', 5, 1)
entries['dev/null'] = (stat.S_IFCHR | 0o666, b'', 1, 3)
for name, (source, flags) in programs.items():
    target = OUT / ('arm-' + name)
    subprocess.run(['wsl', '-d', 'archlinux', '--exec', wsl(zig), 'cc',
                    '-target', 'arm-linux-musleabihf', '-static', '-O1', '-UNDEBUG',
                    *flags, wsl(ROOT/source), '-o', wsl(target)], check=True, timeout=300)
    file(('bin/' if name == 'tvui' else 'opt/tests/') + name, target.read_bytes(), 0o755)

busybox = (ROOT / 'local/downloads/busybox.static').read_bytes()
file('bin/busybox', busybox, 0o755)
for name in ('sh', 'ash', 'mount', 'umount', 'mkdir', 'cat', 'echo', 'ls', 'uname',
             'dmesg', 'sleep', 'ps', 'grep', 'sed', 'awk', 'head', 'tail', 'wc', 'printf',
             'readlink', 'kill', 'killall', 'timeout', 'sha256sum', 'find', 'sort', 'env',
             'free', 'df', 'uptime', 'date', 'stty', 'id', 'true', 'false', 'clear', 'tty',
             'touch', 'rm', 'rmdir', 'ln', 'cp', 'mv', 'sync', 'test', 'expr', 'setsid', 'chmod', 'tr'):
    link('bin/' + name, 'busybox')
link('sbin/poweroff', '../bin/busybox')
link('sbin/reboot', '../bin/busybox')
link('usr/bin/env', '../../bin/busybox')
link('etc/mtab', '/proc/mounts')
file('etc/os-release', b'NAME="AU8000 experimental Linux userspace"\nID=au8000-lab\nVERSION_ID=0.7\nPRETTY_NAME="AU8000 Lab 0.7 (QEMU virt only)"\n')
file('etc/passwd', b'root:x:0:0:root:/root:/bin/sh\n')
file('etc/group', b'root:x:0:\n')
file('etc/profile', b'export PATH=/bin:/sbin:/usr/bin\nexport HOME=/root TERM=linux\nexport PS1="au8000-lab# "\n')
file('init', b'''#!/bin/sh
export PATH=/bin:/sbin:/usr/bin HOME=/root TERM=linux
mount -t proc proc /proc || exit 1
mount -t sysfs sysfs /sys || exit 1
mount -t devtmpfs devtmpfs /dev || exit 1
mkdir -p /dev/pts /run /tmp
mount -t devpts devpts /dev/pts || exit 1
chmod 1777 /tmp
exec </dev/console >/dev/console 2>&1
echo AU8000_LAB_INIT_READY
cat /etc/os-release
uname -a
if grep -q 'au8000.mode=interactive' /proc/cmdline; then
    echo 'Interactive serial shell; this image is for QEMU virt only.'
    while :; do setsid sh -i </dev/ttyAMA0 >/dev/ttyAMA0 2>&1; done
fi
fail=0
check() {
    label=$1; shift
    echo "LAB_CHECK_BEGIN=$label"
    if "$@"; then echo "LAB_CHECK_PASS=$label"; else echo "LAB_CHECK_FAIL=$label"; fail=1; fi
}
check payloads sha256sum -c /usr/share/au8000/SHA256SUMS
check shell sh -c 'n=6; test "$((n*7))" = 42 && test -r /proc/version && test -d /sys/class'
check console /bin/tvui --selftest-console
check apps /bin/tvui --selftest-apps
check catalog /bin/tvui --list-apps
for test in term-test apps-test term-regress files-regress component-extra; do
    check "$test" timeout -s KILL 180 "/opt/tests/$test"
done
if [ "$fail" = 0 ]; then echo AU8000_LAB_SELFTEST_PASS; else echo AU8000_LAB_SELFTEST_FAIL; fi
sync
poweroff -f
while :; do sleep 3600; done
''', 0o755)
file('usr/share/au8000/NOTICE', b'This is an experimental local QEMU virt initramfs, not Samsung firmware.\nBusyBox 1.37.0-r20 static ARMv7 payload comes from Alpine Linux (GPL-2.0-only).\nSource package: https://gitlab.alpinelinux.org/alpine/aports/-/tree/3.22-stable/main/busybox\nThe TV native managed loader is neither included nor needed in this image.\nThe UI uses public-domain font8x8 data.\n')
manifest = {
    'name': 'AU8000 independent userspace laboratory', 'version': '0.7',
    'hardware_target': 'QEMU virt ARMv7 ONLY', 'not_tv_firmware': True,
    'native_execution': 'Static musl binaries executed directly by Linux; no managed loader',
    'kernel': json.loads((OUT/'downloads/kernel-provenance.json').read_text(encoding='utf-8')),
    'busybox_sha256': digest(busybox),
    'limitations': ['Serial guest; no guest compositor, networking or audio configured.',
                    'No Samsung drivers, bootloader, firmware or hardware compatibility implied.',
                    'TV browser bridge is unavailable in this independent guest.'],
    'files': {name: digest(data) for name, (mode, data, _, _) in sorted(entries.items())
              if stat.S_ISREG(mode)},
}
file('usr/share/au8000/manifest.json', (json.dumps(manifest,indent=2)+'\n').encode())
checksums = ''.join(digest(data)+'  /'+name+'\n' for name,(mode,data,_,_) in sorted(entries.items()) if stat.S_ISREG(mode))
file('usr/share/au8000/SHA256SUMS', checksums.encode())

archive = bytearray()
def cpio_entry(name, mode, data, inode, major=0, minor=0):
    encoded = name.encode() + b'\0'
    fields = [inode, mode, 0, 0, 2 if stat.S_ISDIR(mode) else 1, EPOCH,
              len(data), 0, 0, major, minor, len(encoded), 0]
    archive.extend(b'070701'+''.join(f'{n:08x}' for n in fields).encode()+encoded)
    archive.extend(b'\0' * (-len(archive) % 4))
    archive.extend(data)
    archive.extend(b'\0' * (-len(archive) % 4))
for inode,(name,(mode,data,major,minor)) in enumerate(sorted(entries.items()),1):
    cpio_entry(name,mode,data,inode,major,minor)
cpio_entry('TRAILER!!!',0,b'',len(entries)+1)
archive.extend(b'\0' * (-len(archive) % 512))
initramfs = gzip.compress(bytes(archive), compresslevel=9, mtime=EPOCH)
(OUT/'au8000-lab-0.7.cpio.gz').write_bytes(initramfs)
with tarfile.open(OUT/'au8000-lab-0.7.rootfs.tar','w') as tar:
    for name,(mode,data,major,minor) in sorted(entries.items()):
        item=tarfile.TarInfo(name); item.mode=stat.S_IMODE(mode); item.mtime=EPOCH
        if stat.S_ISDIR(mode): item.type=tarfile.DIRTYPE
        elif stat.S_ISLNK(mode): item.type=tarfile.SYMTYPE; item.linkname=data.decode()
        elif stat.S_ISCHR(mode): item.type=tarfile.CHRTYPE; item.devmajor=major; item.devminor=minor
        else: item.size=len(data)
        tar.addfile(item,io.BytesIO(data) if stat.S_ISREG(mode) else None)
manifest['initramfs_sha256']=digest(initramfs)
manifest['rootfs_tar_sha256']=digest((OUT/'au8000-lab-0.7.rootfs.tar').read_bytes())
(OUT/'rootfs-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
print(json.dumps({key:manifest[key] for key in ('version','hardware_target','initramfs_sha256','rootfs_tar_sha256')},indent=2))
