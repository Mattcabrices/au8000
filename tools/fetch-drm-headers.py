"""Fetch and verify unmodified Linux v4.1 DRM UAPI headers, including licenses."""
import hashlib
import json
from pathlib import Path
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'local/includes/drm'
EXPECTED = {
    'drm.h': '52e1c6700b45a6cd4aef6a1a681af94925dbdcd31e3fff46890c5bf1c75c6404',
    'drm_mode.h': '4387488ae9cdde52f478256be462a84bef2076c61f447f2089fc46bc199c406e',
}
OUT.mkdir(parents=True, exist_ok=True)
records = {}
for name, expected in EXPECTED.items():
    url = 'https://raw.githubusercontent.com/torvalds/linux/v4.1/include/uapi/drm/' + name
    data = urllib.request.urlopen(url, timeout=25).read()
    digest = hashlib.sha256(data).hexdigest()
    if digest != expected:
        raise SystemExit('Unexpected header hash: ' + name)
    (OUT / name).write_bytes(data)
    records[name] = {'url': url, 'sha256': digest}
(OUT / 'provenance.json').write_text(json.dumps(records, indent=2) + '\n', encoding='utf-8')
print('Verified Linux v4.1 DRM headers and preserved their license notices')
