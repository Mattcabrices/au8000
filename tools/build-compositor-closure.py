"""Build the tested compositor closure, including its required XKB data tree."""
import hashlib
import json
from pathlib import Path, PurePosixPath
import runpy
import sys
import tarfile

ROOT=Path(__file__).resolve().parents[1]
source=ROOT/'local/independent-os/desktop-packages.rootfs.tar'
out=ROOT/'local/image-trim'
out.mkdir(parents=True,exist_ok=True)
prefix='usr/share/X11/xkb'
extras=[]
with tarfile.open(source) as archive:
    for item in archive:
        name=str(PurePosixPath(item.name))
        if name==prefix or name.startswith(prefix+'/'):
            if name.startswith('/') or '..' in PurePosixPath(name).parts:
                raise SystemExit('Invalid XKB archive path')
            extras.append(name)
if not extras:
    raise SystemExit('Required XKB data missing from package archive')
# The component tool retains one --extra path at a time, not a whole tree.
# Expand the observed runtime data requirement explicitly and reproducibly.
sys.argv=[str(ROOT/'tools/image-trim/imagetrim.py'),
          '--input',str(source),
          '--output',str(out/'compositor-runtime.tar'),
          '--manifest',str(out/'runtime-manifest.json'),
          '--no-compress-estimate']
for name in sorted(set(extras)):
    sys.argv+=['--extra',name]
print('XKB_DATA_ENTRIES='+str(len(extras)),flush=True)
runpy.run_path(sys.argv[0],run_name='__main__')
