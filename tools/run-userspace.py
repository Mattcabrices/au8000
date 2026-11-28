"""Manually run a program from the installed AU8000 bootstrap release."""
import argparse
from pathlib import Path
import re
import shlex
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('program', choices=('ui', 'apps', 'files', 'terminal', 'browser', 'list-apps', 'shell', 'uname'))
parser.add_argument('--release', help='Select a specific installed release')
parser.add_argument('--seconds', type=int, default=120)
parser.add_argument('--shell-command', default='echo AU8000_USERSPACE_OK')
args = parser.parse_args()
if not 1 <= args.seconds <= 240:
    parser.error('--seconds must be between 1 and 240')
selected = ROOT / 'local/build/userspace-installed-release.txt'
if not selected.exists():
    selected = ROOT / 'local/build/userspace-release.txt'
release = args.release or selected.read_text().strip()
if not re.fullmatch(r'0[.][0-9]+-[0-9a-f]{12}', release):
    parser.error('Unexpected release identifier')
base = '/opt/usr/local/au8000/releases/' + release
command = ['env', 'DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1', 'AU8000_LOADER=' + base + '/runtime/elf-run.dll', '/usr/bin/dotnet', base + '/runtime/elf-run.dll']
if args.program in ('ui', 'apps', 'files', 'terminal', 'browser'):
    command += [base + '/bin/tvui', '--path', '/run/wayland-0', '--max-seconds', str(args.seconds)]
    if args.program != 'ui':
        command += ['--app', args.program]
elif args.program == 'list-apps':
    command += [base + '/bin/tvui', '--list-apps']
else:
    command += [base + '/bin/busybox.static']
    command += ['sh', '-c', args.shell_command] if args.program == 'shell' else ['uname', '-sr']
result = subprocess.run([sys.executable, str(ROOT / 'tools/tv-exec.py'),
    '--command', shlex.join(command), '--label', 'installed-' + args.program,
    '--command-timeout', str(args.seconds + 30)])
raise SystemExit(result.returncode)
