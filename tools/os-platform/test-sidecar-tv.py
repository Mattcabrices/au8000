"""Run the nonvisual sidecar smoke test under the shared serialized TV transport."""
from datetime import datetime, timezone
from pathlib import Path
import base64,json,subprocess,sys,tarfile
ROOT=Path(__file__).resolve().parents[2]
meta=json.loads((ROOT/'local/os-platform-hardening/sidecar-smoke-latest.json').read_text())
out=Path(meta['directory'])
host=json.loads((out/'host-result.json').read_text())
if not host['passed']:raise SystemExit('Host validation must pass first')
attempt=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
label='sidecar-smoke-'+attempt
for name in ['run-sidecar-smoke-tv.sh','test-sidecar-tv.py']:
 (out/(attempt+'-'+name)).write_bytes((ROOT/'tools/os-platform'/name).read_bytes())
r=subprocess.run([sys.executable,str(ROOT/'tools/tv-exec.py'),
 '--script',str(ROOT/'tools/os-platform/run-sidecar-smoke-tv.sh'),
 '--artifact',meta['artifact'],'--label',label,'--command-timeout','150'],
 capture_output=True,text=True,timeout=195)
evidence=sorted((ROOT/'local/evidence').glob('*-'+label+'.json'))
if not evidence:
 print(r.stdout);print(r.stderr);raise SystemExit(r.returncode or 1)
e=evidence[-1];data=json.loads(e.read_text())
commands=data.get('commands',[]);stdout=commands[0].get('stdout','') if commands else ''
head,sep,tail=stdout.partition('SIDECAR_RESULTS_BEGIN\n')
archive_ok=False
if sep and 'SIDECAR_RESULTS_END' in tail:
 payload=base64.b64decode(tail.split('SIDECAR_RESULTS_END',1)[0])
 archive=out/('tv-results-'+attempt+'.tar');archive.write_bytes(payload)
 dest=out/('tv-results-'+attempt);dest.mkdir(exist_ok=False)
 with tarfile.open(archive) as t:
  members=t.getmembers()
  for m in members:
   # The target archive has only single-level result files. Reject links/dirs.
   name=m.name.removeprefix('./')
   if not m.isfile() or '/' in name or '\\' in name or not name.endswith(('.log','.ids','.conf')):
    raise ValueError('Unexpected TV result member: '+m.name)
  t.extractall(dest,members=members,filter='data')
 archive_ok=True
text=head+(tail.split('SIDECAR_RESULTS_END',1)[1] if 'SIDECAR_RESULTS_END' in tail else '')
(out/('tv-validation-'+attempt+'.log')).write_text(text)
(out/'tv-validation.log').write_text(text)
passed=(r.returncode==0 and 'SIDECAR_SMOKE_RESULT checks=11 failures=0' in text
 and 'SIDECAR_CONTROLLER_EXIT=0' in text and 'SIDECAR_TEMP_REMOVED' in text and archive_ok)
result={'passed':passed,'exit_code':r.returncode,'evidence':str(e),
 'archive_extracted':archive_ok,'log':str(out/'tv-validation.log'),
 'artifact_sha256':meta['sha256'],'source_sha256':meta['source_sha256']}
(out/('tv-result-'+attempt+'.json')).write_text(json.dumps(result,indent=2))
(out/'tv-result.json').write_text(json.dumps(result,indent=2))
print(text);print(r.stderr);print(json.dumps(result,indent=2))
raise SystemExit(0 if passed else 1)
