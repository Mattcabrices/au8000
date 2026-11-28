"""Publish tools/web-server/site/ to the TV web server behind mattcabrices.com.

Usage (from anywhere):  python C:\\AU8000\\tools\\web-server\\publish_site.py
Or double-click "Publish mattcabrices.com.cmd" in the same folder.

What it does:
  1. Checks the site folder (index.html present, only web file types, no hidden files).
  2. Makes sure the PC's SDB link to the TV is connected (reconnects if needed).
  3. Packs site/ into a tar and sends it to the TV with tools/tv-exec.py.
     On the TV the files are updated in place (the server keeps the folder open,
     so it is never renamed), and files you deleted locally are removed there too.
     The previous version is kept at /opt/usr/local/au8000/web/site.previous.
  4. Checks the TV serves the new index.html and that https://mattcabrices.com answers.
"""
import hashlib
import re
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]          # C:\AU8000
SITE = Path(__file__).resolve().parent / 'site'
SDB = ROOT / 'local/tizen-studio/data/tools/sdb.exe'
TV = '192.168.1.66'
ALLOWED = {'.html', '.css', '.js', '.txt', '.json', '.png', '.jpg', '.jpeg', '.webp',
           '.gif', '.svg', '.ico', '.woff2'}
MAX_TOTAL = 40 * 1024 * 1024

REMOTE = r'''set -eu
B=/opt/usr/local/au8000/web
T=$(mktemp -d /tmp/pub.XXXXXX); trap 'rm -rf "$T"' EXIT
curl -fsS --max-time 120 "__ARTIFACT_URL__" -o "$T/u.tar"
echo "__ARTIFACT_SHA256__  $T/u.tar" | sha256sum -c -
mkdir "$T/x"; tar -xf "$T/u.tar" -C "$T/x"
test -f "$T/x/site/index.html"
# auweb keeps the site folder itself open, so update it in place (never rename it).
rm -rf "$B/site.previous"; cp -rp "$B/site" "$B/site.previous"
cp -r "$T/x/site/." "$B/site/"
(cd "$B/site" && find . -type f) | while IFS= read -r f; do
  [ -e "$T/x/site/$f" ] || { rm -f "$B/site/$f"; echo "removed $f"; }
done
find "$B/site" -mindepth 1 -depth -type d | while IFS= read -r d; do rmdir "$d" 2>/dev/null || true; done
find "$B/site" -type d -exec chmod 755 {} +; find "$B/site" -type f -exec chmod 644 {} +; sync
echo "FILES:"; (cd "$B/site" && find . -type f | sort)
echo "SERVICE: $(systemctl is-active au8000-web.service || true)"
echo "INDEX_SHA: $(curl -fsS --max-time 10 http://127.0.0.1:8088/index.html | sha256sum | cut -d' ' -f1)"
'''


def check_site():
    files, total = [], 0
    for p in sorted(SITE.rglob('*')):
        rel = p.relative_to(SITE)
        if any(part.startswith('.') for part in rel.parts):
            sys.exit(f'Hidden file or folder not allowed (the TV server refuses them): {rel}')
        if p.is_symlink():
            sys.exit(f'Shortcuts/links are not allowed: {rel}')
        if p.is_file():
            if p.suffix.lower() not in ALLOWED:
                sys.exit(f'Unsupported file type: {rel}  (allowed: {", ".join(sorted(ALLOWED))})')
            files.append(p)
            total += p.stat().st_size
    if not (SITE / 'index.html').is_file():
        sys.exit('site/index.html is missing.')
    if total > MAX_TOTAL:
        sys.exit(f'Site is {total / 1e6:.1f} MB; keep it under {MAX_TOTAL // 1e6:.0f} MB (shrink photos first).')
    print(f'Site folder OK: {len(files)} files, {total / 1024:.0f} KB')
    return files


def ensure_sdb():
    out = subprocess.run([str(SDB), 'devices'], capture_output=True, text=True).stdout
    if TV in out and 'device' in out.split(TV, 1)[1].splitlines()[0]:
        return
    print('Reconnecting to the TV...')
    subprocess.run([str(SDB), 'kill-server'], capture_output=True)
    time.sleep(2)
    r = subprocess.run([str(SDB), 'connect', TV], capture_output=True, text=True)
    if 'connected' not in (r.stdout + r.stderr):
        sys.exit('Could not reach the TV. Is it on and on the network? ' + (r.stdout + r.stderr).strip())


def build_tar(files, path):
    with tarfile.open(path, 'w', format=tarfile.USTAR_FORMAT) as tar:
        for p in files:
            info = tar.gettarinfo(str(p), arcname='site/' + p.relative_to(SITE).as_posix())
            info.uid = info.gid = 0
            info.uname = info.gname = 'root'
            info.mode = 0o644
            with open(p, 'rb') as fh:
                tar.addfile(info, fh)


def main():
    files = check_site()
    ensure_sdb()
    local_sha = hashlib.sha256((SITE / 'index.html').read_bytes()).hexdigest()
    with tempfile.TemporaryDirectory(prefix='publish-site-') as tmp:
        tar_path = Path(tmp) / 'site.tar'
        script = Path(tmp) / 'publish.sh'
        build_tar(files, tar_path)
        script.write_text(REMOTE, encoding='utf-8', newline='\n')
        print('Sending to the TV...')
        r = subprocess.run([sys.executable, str(ROOT / 'tools/tv-exec.py'), '--script', str(script),
                            '--label', 'publish-site', '--artifact', str(tar_path),
                            '--command-timeout', '180'], cwd=ROOT, capture_output=True, text=True)
    out = r.stdout + r.stderr
    if r.returncode != 0:
        print(out)
        sys.exit('Publish FAILED on the TV. The old site is still being served.')
    ok = f'INDEX_SHA: {local_sha}' in out and 'SERVICE: active' in out
    print('TV: ' + ('serving the new version' if ok else 'copied, but the check did not match:\n' + out))
    try:
        req = urllib.request.Request('https://mattcabrices.com/', headers={'Cache-Control': 'no-cache',
                                     # Cloudflare blocks Python's default user agent.
                                     'User-Agent': 'Mozilla/5.0 (site-publish-check)'})
        with urllib.request.urlopen(req, timeout=20) as resp:
            body = resp.read()
        # Cloudflare injects its Web Analytics beacon <script> for browsers; ignore that tag.
        body = re.sub(rb'<script[^>]*cloudflareinsights[^>]*></script>\r?\n?', b'', body)
        live = hashlib.sha256(body).hexdigest() == local_sha
        print('mattcabrices.com: ' + ('LIVE with your changes' if live else f'answered {resp.status}, '
              'but not the new page yet (try again in a minute)'))
    except Exception as e:  # noqa: BLE001
        print(f'mattcabrices.com: not reachable from this PC right now ({e}). '
              'Check the "Mattcabrices TV tunnel" task is running.')
        ok = False
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
