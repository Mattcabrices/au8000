"""Local chat integration checks: fake TLS credentials/responses, no real API calls."""
from pathlib import Path
import hashlib, importlib.util, json, os, signal, subprocess, sys, tempfile, time
ROOT=Path(__file__).resolve().parents[2]
if os.name=='nt':
 raise SystemExit(subprocess.call(['wsl','-d','archlinux','--exec','python3','/mnt/c/AU8000/tools/chat-common/test-chat-apps.py']))
sys.path[:0]=[str(ROOT/'tools/app-control'),str(ROOT/'tools/claude-app/tests')]
from appctl import SocketTransport,parse_kv,parse_output,output_payload
from fake_api import FakeApi
spec=importlib.util.spec_from_file_location('wltests',ROOT/'tools/tests/wayland/run-wayland-tests.py')
wl=importlib.util.module_from_spec(spec);spec.loader.exec_module(wl)
out=ROOT/'local/ai-apps/tests'/time.strftime('%Y%m%dT%H%M%SZ',time.gmtime());out.mkdir(parents=True)
cli=ROOT/'local/ai-apps/build-host/deepseek-cli';gui=ROOT/'local/ai-apps/claude-host/claude-app'
checks=[]
def save():
 result={'passed':bool(checks) and all(x['pass'] for x in checks),'checks':checks,'count':len(checks),'binaries':{str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in (cli,gui)}}
 (out/'results.json').write_text(json.dumps(result,indent=2))
def check(name,ok):
 checks.append({'name':name,'pass':bool(ok)});print(('PASS ' if ok else 'FAIL ')+name,flush=True);save()
 if not ok:raise AssertionError(name)
def wait(fn,limit=8):
 end=time.monotonic()+limit
 while time.monotonic()<end:
  try:
   v=fn()
   if v:return v
  except (FileNotFoundError,ConnectionError,OSError):pass
  time.sleep(.02)
 raise AssertionError('deadline')
with tempfile.TemporaryDirectory(prefix='au-chat-tests-') as temp:
 tmp=Path(temp);key=tmp/'api-key';fakekey='local-test-only-ChatKey123';key.write_text(fakekey);key.chmod(0o600)
 pki=tmp/'pki';pki.mkdir()
 def ssl(*args):subprocess.run(['openssl',*args],cwd=pki,check=True,capture_output=True)
 ssl('req','-x509','-newkey','ec','-pkeyopt','ec_paramgen_curve:P-256','-nodes','-days','1','-subj','/CN=Local Chat Test CA','-keyout','ca.key','-out','ca.pem','-addext','basicConstraints=critical,CA:TRUE')
 ssl('req','-newkey','ec','-pkeyopt','ec_paramgen_curve:P-256','-nodes','-subj','/CN=localhost','-keyout','server.key','-out','server.csr')
 (pki/'server.ext').write_text('subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\nextendedKeyUsage=serverAuth\n')
 ssl('x509','-req','-in','server.csr','-CA','ca.pem','-CAkey','ca.key','-CAcreateserial','-days','1','-out','server.pem','-extfile','server.ext')
 api=FakeApi(str(pki/'server.pem'),str(pki/'server.key'),fakekey)
 processes=[]
 def spawn(name,extra=(),keyfile=key):
  sock=tmp/(name+'.sock');log=(out/(name+'.log')).open('w')
  p=subprocess.Popen([str(cli),'--control',str(sock),'--key-file',str(keyfile),'--ca-file',str(pki/'ca.pem'),'--api-url',api.url(),'--no-stdin','--max-seconds','45',*extra],stdout=log,stderr=subprocess.STDOUT)
  processes.append((p,log));wait(sock.exists);return p,sock
 def req(sock,op,data=b''):return SocketTransport(str(sock),timeout=3).request(op,0,data)
 def status(sock):
  code,data=req(sock,1);assert code==0;return parse_kv(data)
 def stop(p,sock):
  p.send_signal(signal.SIGTERM);p.wait(timeout=5);check('socket cleanup '+sock.name,not sock.exists())
 try:
  r=subprocess.run([str(cli),'--demo','--control','none','--once','Hello TV'],capture_output=True,text=True,timeout=5)
  check('CLI offline conversation',r.returncode==0 and 'Demo reply 1: Hello TV' in r.stdout)
  api.reset('ok');p,sock=spawn('cli')
  check('PC submit first turn',req(sock,2,b'Hello from PC')[0]==0);wait(lambda:status(sock)['replies']=='1')
  exact='Second turn caf\u00e9 \u65e5\u672c\u8a9e\n$(uname) `id`'
  check('PC submit second turn',req(sock,2,exact.encode())[0]==0);wait(lambda:status(sock)['replies']=='2')
  b=api.requests[-1]['body']
  check('DeepSeek endpoint schema',b['model']=='deepseek-flash' and b['thinking']=={'type':'disabled'} and 'fallbacks' not in b)
  check('CLI preserves exact prompt bytes',b['messages'][-1]['content']==exact)
  check('history retained',len(b['messages'])==3 and b['messages'][1]['content'][0]['signature'].startswith('sig-1'))
  check('TLS auth reaches fake server',all(x['key_ok'] for x in api.requests))
  rc,data=req(sock,3,output_payload(0,65500));check('PC output readable',rc==0 and b'DeepSeek:' in parse_output(data)['data'])
  check('new conversation',req(sock,5,b'new')[0]==0 and status(sock)['turns']=='0')
  voice=ROOT/'local/voice-input/host/voice-input';tone=tmp/'synthetic-tone.wav'
  vr=subprocess.run([str(voice),'make-fixture','--out',str(tone)],capture_output=True,timeout=5)
  check('voice fixture audio generated',vr.returncode==0 and tone.exists())
  transcript='Synthetic voice caf\u00e9 \u65e5\u672c\u8a9e $(uname)'
  vr=subprocess.run([str(voice),'run','--wav',str(tone),'--fixture-text',transcript,'--socket',str(sock),'--send'],capture_output=True,timeout=5)
  check('voice adapter submits to real chat app',vr.returncode==0)
  wait(lambda:status(sock)['replies']=='3')
  check('voice transcript preserved through API boundary',api.requests[-1]['body']['messages'][-1]['content']==transcript)
  req(sock,5,b'new')
  api.reset('slow');req(sock,2,b'Wait please');wait(lambda:len(api.requests)==1)
  worker=int(status(sock)['worker_pid']);check('busy rejects duplicate',req(sock,2,b'duplicate')[0]==5)
  check('cancel acknowledged',req(sock,4)[0]==0);wait(lambda:status(sock)['busy']=='0')
  check('cancel reaps worker',not Path('/proc',str(worker)).exists() and status(sock)['turns']=='0')
  api.release.set();stop(p,sock)
  api.reset('slow');p,sock=spawn('timeout',['--timeout','1'])
  req(sock,2,b'Timeout');wait(lambda:len(api.requests)==1);wait(lambda:status(sock)['busy']=='0')
  check('timeout rolls back turn',status(sock)['turns']=='0');api.release.set();stop(p,sock)
  api.reset('ok');p,sock=spawn('missing-key',keyfile=tmp/'absent')
  check('no key blocks network',req(sock,2,b'hello')[0]==9 and not api.requests);stop(p,sock)
  r=subprocess.run(['qemu-arm-static',str(ROOT/'local/ai-apps/build-arm/deepseek-cli'),'--demo','--control','none','--once','ARM TV'],capture_output=True,text=True,timeout=15)
  check('ARM CLI conversation',r.returncode==0 and 'Demo reply 1: ARM TV' in r.stdout)
  api.reset('ok');c=wl.Case('claude-gui',str(gui),str(out/'gui'))
  try:
   srv=c.server([wl.COMP,wl.SEAT,wl.XDG,wl.SHM]);gsock=tmp/'gui.sock'
   c.start('--max-seconds','60','--control',str(gsock),'--key-file',str(key),'--ca-file',str(pki/'ca.pem'),'--api-url',api.url())
   check('GUI first frame',c.wait_frames(1));check('GUI has OSK off',status(gsock)['osk_enabled']=='0')
   check('GUI PC submit',req(gsock,2,b'Hello GUI')[0]==0)
   check('GUI receives API response',srv.wait(lambda:'CLAUDE_REPLY status=0' in c.stdout(),10))
   srv.key(61,1);srv.key(61,0);srv.pump(.1)
   check('F3 cannot enable OSK',status(gsock)['osk_enabled']=='0')
   check('GUI transcript retains turn',status(gsock)['turns']=='2')
   check('GUI UTF-8 submit',req(gsock,2,exact.encode())[0]==0)
   wait(lambda:status(gsock)['turns']=='4' and status(gsock)['busy']=='0')
   check('GUI preserves exact prompt bytes',api.requests[-1]['body']['messages'][-1]['content']==exact)
   check('blank prompt rejected',req(gsock,2,b' \n\t')[0]==4)
   check('GUI Back clean exit',c.quit_with_esc()==0);check('GUI control socket removed',not gsock.exists());check('GUI protocol clean',not srv.violations)
  finally:c.finish()
  # No-key remote OK attempts the standard website handoff. On the host the
  # Samsung launcher is absent, so failure must leave the GUI usable.
  c=wl.Case('claude-no-key-website',str(gui),str(out/'gui-website'))
  try:
   srv=c.server([wl.COMP,wl.SEAT,wl.XDG,wl.SHM]);gsock=tmp/'no-key-gui.sock'
   c.start('--max-seconds','30','--control',str(gsock),'--key-file',str(tmp/'absent'))
   check('no-key GUI first frame',c.wait_frames(1))
   srv.key(28,1);srv.key(28,0)
   check('remote OK requests official website',srv.wait(lambda:'CLAUDE_WEB_LAUNCH requested' in c.stdout(),5))
   check('browser startup failure is bounded',srv.wait(lambda:'CLAUDE_WEB_LAUNCH failed' in c.stdout(),5))
   check('browser failure preserves GUI',c.proc.poll() is None and status(gsock)['osk_enabled']=='0')
   check('website failure Back clean exit',c.quit_with_esc()==0)
   check('website failure socket cleanup',not gsock.exists())
  finally:c.finish()
  for _,log in processes:log.flush()
  check('key absent from logs',all(fakekey not in f.read_text(errors='replace') for f in out.rglob('*.log')))
 except Exception as error:
  checks.append({'name':'unexpected failure','pass':False,'error':repr(error)});save();raise
 finally:
  for p,log in processes:
   if p.poll() is None:p.terminate();p.wait(timeout=5)
   log.close()
  api.stop()
print('RESULT',out, json.dumps({'passed':all(x['pass'] for x in checks),'checks':len(checks)}),flush=True)
