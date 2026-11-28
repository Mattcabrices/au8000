"""Fetch pinned local-QEMU ARM kernel inputs from the official Alpine mirror."""
import hashlib
import json
from pathlib import Path
import urllib.request

OUT=Path(__file__).resolve().parents[1]/'local/independent-os/downloads'
OUT.mkdir(parents=True,exist_ok=True)
BASE='https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/armv7/netboot/'
FILES={
 'config-6.12.115-0-lts':('config-6.12.115-0-lts','4287bfd506c69dec36431d1577f9a47ed305ae4808362242067ea535c6d968ec',262712),
 'vmlinuz-lts-6.12.115':('vmlinuz-lts','d95826899ef1c3e05286efa15fdb4b4f985fa841f288533e94620d8fd7b1741a',8069632),
}
manifest={'purpose':'Local QEMU ARM virt ONLY; not a Samsung TV kernel','files':{}}
for name,(remote,expected,size) in FILES.items():
    path=OUT/name
    if path.exists():
        data=path.read_bytes()
    else:
        with urllib.request.urlopen(BASE+remote,timeout=90) as response:
            data=response.read(size+1)
    actual=hashlib.sha256(data).hexdigest()
    if len(data)!=size or actual!=expected:
        raise SystemExit('Pinned input mismatch for '+name+'; mirror contents may have changed. No image was built.')
    if not path.exists():
        part=path.with_suffix(path.suffix+'.part')
        part.write_bytes(data); part.replace(path)
    manifest['files'][name]={'url':BASE+remote,'sha256':actual,'size':size}
    print(name,actual)
config=(OUT/'config-6.12.115-0-lts').read_text(encoding='utf-8')
for option in ('ARCH_VIRT','SERIAL_AMBA_PL011_CONSOLE','BLK_DEV_INITRD','RD_GZIP','DEVTMPFS'):
    if 'CONFIG_'+option+'=y' not in config.splitlines():
        raise SystemExit('Required emulator kernel option missing: '+option)
(OUT/'kernel-provenance.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
print('Pinned emulator inputs verified; these are not TV firmware.')
