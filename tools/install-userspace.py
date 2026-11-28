"""Install the current versioned package and record a successful selection."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'local/build'
release = (BUILD / 'userspace-release.txt').read_text().strip()
if not re.fullmatch(r'0[.][0-9]+-[0-9a-f]{12}', release):
    raise SystemExit('Unexpected release identifier')
artifact = BUILD / ('au8000-userspace-' + release + '.tar')
if not artifact.is_file():
    raise SystemExit('Build the userspace package first')
script = (ROOT / 'tools/install-userspace.sh').read_text().replace('RELEASE=__RELEASE__', 'RELEASE=' + release, 1)
with tempfile.TemporaryDirectory(prefix='au8000-install-') as temporary:
    selected = Path(temporary) / 'install.sh'
    selected.write_text(script, newline='\n')
    result = subprocess.run([sys.executable, '-u', str(ROOT / 'tools/tv-exec.py'),
        '--script', str(selected), '--artifact', str(artifact),
        '--label', 'install-userspace-' + release, '--command-timeout', '120'])
if result.returncode == 0:
    (BUILD / 'userspace-installed-release.txt').write_text(release + '\n')
raise SystemExit(result.returncode)
