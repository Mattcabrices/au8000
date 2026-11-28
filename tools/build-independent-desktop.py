"""Overlay the verified native lab on signed ARM compositor packages for QEMU only."""
import argparse
from datetime import datetime, timezone
import gzip
import hashlib
import io
import json
from pathlib import Path, PurePosixPath
import stat
import tarfile

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'local/independent-os'
EPOCH=1767225600
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--profile', choices=['desktop','minimal','browser'], default='desktop')
args=parser.parse_args()
profile=args.profile
version={'desktop':'0.9','minimal':'0.10','browser':'0.11'}[profile]
package_path=OUT/({'desktop':'desktop-packages.rootfs.tar','minimal':'../image-trim/compositor-runtime.tar','browser':'browser-packages.rootfs.tar'}[profile])
database_path=OUT/('browser-package-database.txt' if profile=='browser' else 'desktop-package-database.txt')
entries={}
def sha(data):
    return hashlib.sha256(data).hexdigest()
def load(path):
    with tarfile.open(path) as source:
        for item in source:
            name=str(PurePosixPath(item.name))
            if name=='.': continue
            if name.startswith('/') or '..' in PurePosixPath(name).parts:
                raise ValueError('Unexpected archive path '+name)
            if item.isdir(): mode=stat.S_IFDIR|item.mode; data=b''
            elif item.issym(): mode=stat.S_IFLNK|item.mode; data=item.linkname.encode()
            elif item.ischr(): mode=stat.S_IFCHR|item.mode; data=b''
            elif item.isreg() or item.islnk():
                mode=stat.S_IFREG|item.mode
                data=source.extractfile(item).read()
            else:
                raise ValueError('Unsupported archive entry '+name)
            entries[name]=(mode,data,item.devmajor,item.devminor)
load(package_path)
load(OUT/'au8000-lab-0.7.rootfs.tar')
def file(name,data,mode=0o644):
    entries[name]=(stat.S_IFREG|mode,data.encode() if isinstance(data,str) else data,0,0)
file('bin/au8000-client-check', '''#!/bin/sh
/bin/tvui --app system --max-seconds 5 >/tmp/au8000-client.log 2>&1
result=$?
echo "$result" >/tmp/au8000-client.exit
exit "$result"
''',0o755)
graphics='''echo AU8000_DESKTOP_CHECK_BEGIN
mkdir -p /run/au8000-wayland
chmod 700 /run/au8000-wayland
export XDG_RUNTIME_DIR=/run/au8000-wayland WAYLAND_DISPLAY=wayland-0
weston_result=0
timeout -s KILL 45 /usr/bin/weston --backend=headless --renderer=pixman --shell=kiosk-shell.so --width=1920 --height=1080 --socket=wayland-0 --idle-time=0 --no-config --log=/tmp/au8000-weston.log -- /bin/au8000-client-check || weston_result=$?
cat /tmp/au8000-weston.log
cat /tmp/au8000-client.log
if [ "$weston_result" = 0 ] && [ "$(cat /tmp/au8000-client.exit)" = 0 ] && grep -q 'frames=[1-9][0-9]* releases=[1-9]' /tmp/au8000-client.log; then
    echo LAB_CHECK_PASS=wayland-desktop
else
    echo LAB_CHECK_FAIL=wayland-desktop
    fail=1
fi
if [ "$fail" = 0 ]; then echo AU8000_DESKTOP_SELFTEST_PASS; else echo AU8000_DESKTOP_SELFTEST_FAIL; fi
'''
if profile=='browser':
    file('usr/share/au8000/browser-smoke.html', '<!doctype html><meta charset="utf-8"><title>AU8000 Independent Browser Smoke</title><style>body{background:#101418;color:#e6edf3;font:32px sans-serif;padding:3em}h1{color:#f5a623}.tile{display:inline-block;padding:2em;background:#1e2833;margin:1em}</style><h1>Independent browser</h1><p>This local document is rendered by ARM NetSurf inside the guest.</p><div class="tile">Files</div><div class="tile">Utilities</div>')
    file('bin/au8000-browser-check', '''#!/bin/sh
export GDK_BACKEND=wayland NO_AT_BRIDGE=1 GSETTINGS_BACKEND=memory
export LANG=C.UTF-8 WAYLAND_DEBUG=client
/usr/bin/update-mime-database /usr/share/mime >/tmp/mime.log 2>&1 || true
cat /tmp/mime.log
/usr/bin/glib-compile-schemas /usr/share/glib-2.0/schemas >/tmp/schemas.log 2>&1 || true
/usr/bin/gdk-pixbuf-query-loaders --update-cache >/tmp/pixbuf.log 2>&1 || true
cat /tmp/pixbuf.log
ls -l /usr/share/mime/mime.cache /usr/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache
/usr/bin/netsurf-gtk3 -v file:///usr/share/au8000/browser-smoke.html >/tmp/au8000-browser.log 2>&1 &
browser=$!
passed=0
n=0
while [ "$n" -lt 45 ]; do
    n=$((n+1))
    if grep -q 'set_title("AU8000 Independent Browser Smoke' /tmp/au8000-browser.log && grep -q 'wl_surface.*attach(wl_buffer' /tmp/au8000-browser.log && grep -q 'wl_buffer.*release()' /tmp/au8000-browser.log; then passed=1; break; fi
    kill -0 "$browser" 2>/dev/null || break
    sleep 1
done
if [ "$passed" = 1 ]; then echo AU8000_BROWSER_RENDER_OK; else echo AU8000_BROWSER_RENDER_FAIL; tail -80 /tmp/au8000-browser.log; fi
kill "$browser" 2>/dev/null || true
sleep 1
kill -KILL "$browser" 2>/dev/null || true
wait "$browser" 2>/dev/null || true
grep -E 'set_title|wl_surface.*attach|wl_buffer.*release|browser-smoke|ERROR|CRITICAL|WARNING|cannot|failed' /tmp/au8000-browser.log | tail -60
[ "$passed" = 1 ]
''',0o755)
    browser_check='''export WAYLAND_DISPLAY=wayland-1
echo AU8000_BROWSER_CHECK_BEGIN
browser_result=0
timeout -s KILL 90 /usr/bin/weston --backend=headless --renderer=pixman --shell=kiosk-shell.so --width=1920 --height=1080 --socket=wayland-1 --idle-time=0 --no-config --log=/tmp/au8000-browser-weston.log -- /bin/au8000-browser-check >/tmp/au8000-browser-driver.log 2>&1 || browser_result=$?
cat /tmp/au8000-browser-weston.log
cat /tmp/au8000-browser-driver.log
if [ "$browser_result" = 0 ] && grep -q '^AU8000_BROWSER_RENDER_OK$' /tmp/au8000-browser-driver.log; then
    echo LAB_CHECK_PASS=browser
else
    echo LAB_CHECK_FAIL=browser
    fail=1
fi
if [ "$fail" = 0 ]; then echo AU8000_BROWSER_SELFTEST_PASS; else echo AU8000_BROWSER_SELFTEST_FAIL; fi
'''
    graphics+=browser_check

mode,init,major,minor=entries['init']
init=init.decode().replace('sync\npoweroff -f\n',graphics+'sync\npoweroff -f\n')
file('init',init,0o755)
file('etc/os-release','NAME="AU8000 independent desktop laboratory"\nID=au8000-lab\nVERSION_ID='+version+'\nPRETTY_NAME="AU8000 Lab '+version+' (QEMU virt only)"\n')
checks=''.join(sha(data)+'  /'+name+'\n' for name,(mode,data,_,_) in sorted(entries.items()) if stat.S_ISREG(mode) and name!='usr/share/au8000/SHA256SUMS')
file('usr/share/au8000/SHA256SUMS',checks)
archive=bytearray()
def add(name,mode,data,inode,major=0,minor=0):
    name=name.encode()+b'\0'
    fields=[inode,mode,0,0,2 if stat.S_ISDIR(mode) else 1,EPOCH,len(data),0,0,major,minor,len(name),0]
    archive.extend(b'070701'+''.join(f'{n:08x}' for n in fields).encode()+name)
    archive.extend(b'\0'*(-len(archive)%4)); archive.extend(data); archive.extend(b'\0'*(-len(archive)%4))
for index,(name,(mode,data,major,minor)) in enumerate(sorted(entries.items()),1):
    add(name,mode,data,index,major,minor)
add('TRAILER!!!',0,b'',len(entries)+1)
archive.extend(b'\0'*(-len(archive)%512))
image=gzip.compress(bytes(archive),compresslevel=9,mtime=EPOCH)
path=OUT/('au8000-'+profile+'-'+version+'.cpio.gz')
path.write_bytes(image)
manifest={'version':version,'profile':profile,'target':'QEMU virt ARMv7 ONLY','tv_firmware':False,
          'kernel':json.loads((OUT/'rootfs-manifest.json').read_text(encoding='utf-8'))['kernel'],
          'initramfs_sha256':sha(image),'initramfs_size':len(image),'uncompressed_size':len(archive),
          'package_archive_sha256':sha(package_path.read_bytes()),
          'package_database_sha256':sha(database_path.read_bytes()),
          'native_rootfs_sha256':sha((OUT/'au8000-lab-0.7.rootfs.tar').read_bytes()),
          'file_count':len(entries),'backend':'headless Weston14/pixman plus native xdg-shell UI',
          'limits':['Offscreen compositor inside guest; no physical display, GPU, network or audio configured.',
                    'Minimal profile uses an explicit runtime dependency closure; browser/full profiles retain broader distro dependencies.',
                    'No Samsung boot or driver compatibility established.']}
(OUT/(profile+'-manifest.json')).write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
print(json.dumps(manifest,indent=2))
