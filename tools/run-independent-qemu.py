"""Boot the independent ARM userspace under isolated local QEMU, never on the TV."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
if os.name == 'nt':
    script = '/mnt/' + ROOT.drive[0].lower() + ROOT.as_posix()[2:] + '/tools/run-independent-qemu.py'
    raise SystemExit(subprocess.call(['wsl', '-d', 'archlinux', '--exec', 'python3', script, *sys.argv[1:]]))
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--profile', choices=['lab','desktop','minimal','browser'])
parser.add_argument('--desktop', action='store_true', help='Boot the independent compositor image')
parser.add_argument('--interactive', action='store_true', help='Open the guest serial shell until it is powered off')
parser.add_argument('--timeout', type=int, default=300)
args = parser.parse_args()
profile=args.profile or ('desktop' if args.desktop else 'lab')
if not 30 <= args.timeout <= 900:
    parser.error('--timeout must be 30..900')
out = ROOT/'local/independent-os'
sdk = Path('/var/tmp/au8000-development-sdk')
guestfiles = sdk/'tmp/au8000-lab'
guestfiles.mkdir(parents=True, exist_ok=True)
manifest=json.loads((out/('rootfs-manifest.json' if profile=='lab' else profile+'-manifest.json')).read_text())
kernel=out/'downloads/vmlinuz-lts-6.12.115'
image=out/('au8000-lab-0.7.cpio.gz' if profile=='lab' else 'au8000-'+profile+'-'+manifest['version']+'.cpio.gz')
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
if sha(kernel) != manifest['kernel']['files'][kernel.name]['sha256']:
    raise SystemExit('Kernel hash differs from recorded provenance')
if sha(image) != manifest['initramfs_sha256']:
    raise SystemExit('Initramfs hash differs from manifest')
for source,name in ((kernel,'kernel'), (image,'initramfs.gz')):
    shutil.copyfile(source,guestfiles/name)
cmd = ['chroot', str(sdk), '/usr/bin/qemu-system-arm',
       '-machine', 'virt', '-cpu', 'cortex-a15', '-accel', 'tcg',
       '-m', '768' if profile in ('desktop','browser') else '384', '-smp', '2',
       '-kernel', '/tmp/au8000-lab/kernel', '-initrd', '/tmp/au8000-lab/initramfs.gz',
       '-append', 'console=ttyAMA0 rdinit=/init panic=1 au8000.mode=' + ('interactive' if args.interactive else 'selftest'),
       '-display', 'none', '-serial', 'stdio', '-monitor', 'none', '-nic', 'none', '-no-reboot']
if args.interactive:
    raise SystemExit(subprocess.call(cmd))
start=datetime.now(timezone.utc)
timed_out=False
try:
    result=subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=args.timeout)
    data=result.stdout; exitcode=result.returncode
except subprocess.TimeoutExpired as error:
    timed_out=True; data=error.stdout or b''; exitcode=None
text=data.decode('utf-8', errors='replace').replace('\r','')
log=out/('qemu-'+start.strftime('%Y%m%dT%H%M%SZ')+'.log')
log.write_text(text,encoding='utf-8')
lines=text.splitlines()
expected=['payloads','shell','console','apps','catalog','term-test','apps-test','term-regress','files-regress','component-extra']
if profile!='lab': expected.append('wayland-desktop')
if profile=='browser': expected.append('browser')
checks={name:('LAB_CHECK_PASS='+name in lines) for name in expected}
marker='AU8000_BROWSER_SELFTEST_PASS' if profile=='browser' else 'AU8000_DESKTOP_SELFTEST_PASS' if profile!='lab' else 'AU8000_LAB_SELFTEST_PASS'
passed=exitcode==0 and not timed_out and marker in lines and all(checks.values()) and 'AU8000_LAB_SELFTEST_FAIL' not in lines
report={'milestone':manifest['version']+' independent '+profile+' demonstration', 'profile':profile, 'passed':passed,
        'hardware_target':'QEMU virt ARMv7 ONLY', 'tv_boot_tested':False,
        'start_utc':start.isoformat(), 'seconds':(datetime.now(timezone.utc)-start).total_seconds(),
        'command':cmd, 'exit_code':exitcode,'timed_out':timed_out,
        'checks':checks, 'kernel_sha256':sha(kernel),'initramfs_sha256':sha(image),'log':str(log.relative_to(ROOT))}
(out/('qemu-result.json' if profile=='lab' else 'qemu-'+profile+'-result.json')).write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8')
for line in lines:
    if line.startswith(('LAB_CHECK_', 'AU8000_LAB_', 'AU8000_DESKTOP_', 'AU8000_BROWSER_', 'Linux version', 'Kernel panic')):
        print(line)
print(json.dumps({'passed':passed,'exit_code':exitcode,'timed_out':timed_out,'seconds':report['seconds'],'log':str(log)},indent=2))
raise SystemExit(0 if passed else 1)
