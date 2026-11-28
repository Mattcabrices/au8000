"""Build isolated sidecar smoke artifacts; no TV connection or installed changes."""
from datetime import datetime, timezone
from pathlib import Path
import hashlib,json,subprocess,tarfile,io
ROOT=Path(__file__).resolve().parents[2]
def wsl(p):
    p=p.resolve()
    return '/mnt/'+p.drive[0].lower()+p.as_posix()[2:]
stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
out=ROOT/'local/os-platform-hardening'/('sidecar-smoke-'+stamp)
out.mkdir()
zig=ROOT/'local/toolchains/zig-0.17.1/zig'
for arch,target in [('host','x86_64-linux-musl'),('arm','arm-linux-musleabihf')]:
    (out/arch).mkdir()
    for name in ['sidecar-smoke','sidecar-fixture','au-init','au-demo']:
        src=ROOT/'tools/os-platform'/(name+'.c')
        subprocess.run(['wsl','-d','archlinux','--exec',wsl(zig),'cc','-target',target,
                        '-static','-std=c11','-Wall','-Wextra','-Werror','-O2',
                        wsl(src),'-o',wsl(out/arch/name)],check=True)
sources={str(p.relative_to(ROOT)).replace('\\','/'):hashlib.sha256(p.read_bytes()).hexdigest()
         for p in [ROOT/'tools/os-platform'/(n+'.c') for n in ['au-init','au-demo','sidecar-fixture','sidecar-smoke']]}
(out/'source-hashes.json').write_text(json.dumps(sources,indent=2))
# Fixed bytes copied into the TV artifact, with in-archive checksums.
data={n:p.read_bytes() for p in (out/'arm').iterdir() if (n:=p.name)}
sums=''.join(hashlib.sha256(b).hexdigest()+'  '+n+'\n' for n,b in sorted(data.items()))
data['SHA256SUMS']=sums.encode()
artifact=out/'sidecar-smoke.tar'
with tarfile.open(artifact,'w') as tar:
    for n,b in sorted(data.items()):
        info=tarfile.TarInfo(n);info.mode=0o700 if n!='SHA256SUMS' else 0o600
        info.size=len(b);info.mtime=1767225600;tar.addfile(info,io.BytesIO(b))
result={'directory':str(out),'artifact':str(artifact),'sha256':hashlib.sha256(artifact.read_bytes()).hexdigest(),'source_sha256':sources}
(out/'build.json').write_text(json.dumps(result,indent=2))
(ROOT/'local/os-platform-hardening/sidecar-smoke-latest.json').write_text(json.dumps(result,indent=2))
print(json.dumps(result,indent=2))
