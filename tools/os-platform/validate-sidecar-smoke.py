"""Validate the sidecar smoke bundle on local Linux; no TV access."""
import json,subprocess
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
meta=json.loads((ROOT/'local/os-platform-hardening/sidecar-smoke-latest.json').read_text())
out=Path(meta['directory']);run=out/'host-run';run.mkdir()
shim=out/'host-launcher'
shim.write_text('#!/bin/sh\nshift\nexec "$@"\n',newline='\n')
def wsl(p):
 p=p.resolve();return '/mnt/'+p.drive[0].lower()+p.as_posix()[2:]
subprocess.run(['wsl','-d','archlinux','--exec','chmod','700',wsl(shim)],check=True)
args=[wsl(out/'host/sidecar-smoke'),wsl(run),wsl(shim),'/dev/null',
      wsl(out/'host/au-init'),wsl(out/'host/sidecar-fixture'),wsl(out/'host/au-demo')]
r=subprocess.run(['wsl','-d','archlinux','--exec',*args],capture_output=True,text=True,timeout=115)
(out/'host-validation.log').write_text(r.stdout+r.stderr)
result={'passed':r.returncode==0 and 'SIDECAR_SMOKE_RESULT checks=11 failures=0' in r.stdout,
        'exit_code':r.returncode,'command':args,'log':str(out/'host-validation.log')}
(out/'host-result.json').write_text(json.dumps(result,indent=2))
print(r.stdout);print(r.stderr);print(json.dumps(result,indent=2))
raise SystemExit(0 if result['passed'] else 1)
