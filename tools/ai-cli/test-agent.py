"""Offline native-agent tests: fake API, temporary workspace, no TV/key access."""
from pathlib import Path
import importlib.util,json,os,signal,subprocess,sys,tempfile,time,hashlib
ROOT=Path(__file__).resolve().parents[2]
if os.name=='nt':raise SystemExit(subprocess.call(['wsl','-d','archlinux','--exec','python3','/mnt/c/AU8000/tools/ai-cli/test-agent.py']))
sys.path[:0]=[str(ROOT/'tools/claude-app/tests'),str(ROOT/'tools/app-control')]
from fake_api import FakeApi,Handler,message
from appctl import SocketTransport,parse_kv
OUT=ROOT/'local/ai-apps/agent-tests'/time.strftime('%Y%m%dT%H%M%SZ',time.gmtime());OUT.mkdir(parents=True)
checks=[]
def check(name,ok):
 checks.append({'name':name,'pass':bool(ok)});print(('PASS ' if ok else 'FAIL ')+name,flush=True)
 (OUT/'results.json').write_text(json.dumps({'passed':all(x['pass'] for x in checks),'checks':checks},indent=2))
 if not ok:raise AssertionError(name)
def call(i,name,**kwargs):return {'type':'tool_use','id':i,'name':name,'input':kwargs}
def scenario(self,api,body):
 n=len(api.requests)
 if api.mode=='idlejob' and n==3:
  self.send_json(200,message([call('jr','read_job',program='job-1')],stop='tool_use'));return
 if n==1 or api.mode=='limit':
  if api.mode=='basic':tools=[call('w','write_file',path='hello.txt',text='Ni Hao caf\u00e9\n'),call('r','read_file',path='hello.txt'),call('u','run_command',program='uname',arguments=['-s'])]
  elif api.mode=='coding':tools=[call('sh','shell',text="cat; printf 'caf\u00e9\\n'; printf 'old value\\n' > code.txt",stdin='INPUT_OK\n'),call('ed','edit_file',path='code.txt',old_text='old',text='new'),call('find','find_files',text='*.txt'),call('search','search_files',text='new'),call('sys','system_info',program='kernel'),call('amb','edit_file',path='code.txt',old_text='absent',text='oops'),call('range','read_file',path='code.txt',offset=4,limit=3)]
  elif api.mode=='jobs':tools=[call('start','start_job',text="printf 'JOB_READY\\n'; sleep 5"),call('wait','shell',text='sleep 0.2'),call('read','read_job',program='job-1'),call('stop','stop_job',program='job-1'),call('done','read_job',program='job-1')]
  elif api.mode=='shelltimeout':tools=[call('st','shell',text='sleep 5 & echo $! > descendant.pid; wait',timeout_ms=100)]
  elif api.mode=='idlejob':tools=[call('ij','start_job',text='echo $$ > job.pid; sleep 30',timeout_ms=300)]
  elif api.mode=='ambiguous':tools=[call('aw','write_file',path='ambiguous.txt',text='same same'),call('ae','edit_file',path='ambiguous.txt',old_text='same',text='changed')]
  elif api.mode=='jobexit':tools=[call('j','start_job',text='sleep 30 & echo $! > descendant.pid; wait')]
  elif api.mode=='paths':tools=[call('p1','read_file',path='../secret'),call('p2','read_file',path='link'),call('p3','write_file',path='linked/file',text='bad'),call('p4','run_command',program='sh',arguments=['-c','id']),call('p5','read_file',path='hardlink'),call('p6','read_file',path='/etc/passwd')]
  elif api.mode=='directory':tools=[call('d','make_directory',path='notes'),call('w','write_file',path='notes/a.txt',text='abc'),call('l','list_files',path='notes'),call('c','run_command',program='wc',arguments=['notes/a.txt'])]
  elif api.mode in ('timeout','cancel'):tools=[call('s','run_command',program='sleep',arguments=['5'],timeout_ms=100 if api.mode=='timeout' else 10000)]
  elif api.mode=='duplicate':tools=[call('dup','write_file',path='should-not-exist',text='bad'),call('dup','read_file',path='hello.txt')]
  elif api.mode=='limit':tools=[call('step'+str(n),'run_command',program='echo',arguments=['hello'])]
  self.send_json(200,message(tools,stop='tool_use'))
 else:self.send_json(200,message([{'type':'text','text':'AGENT_TEST_DONE'}]))
Handler.s_agent=scenario
with tempfile.TemporaryDirectory(prefix='au-agent-test-') as t:
 tmp=Path(t);key=tmp/'key';fakekey='agent-local-test-key';key.write_text(fakekey);key.chmod(0o600)
 pki=tmp/'pki';pki.mkdir()
 def ssl(*args):subprocess.run(['openssl',*args],cwd=pki,check=True,capture_output=True)
 ssl('req','-x509','-newkey','ec','-pkeyopt','ec_paramgen_curve:P-256','-nodes','-days','1','-subj','/CN=Agent Test CA','-keyout','ca.key','-out','ca.pem','-addext','basicConstraints=critical,CA:TRUE')
 ssl('req','-newkey','ec','-pkeyopt','ec_paramgen_curve:P-256','-nodes','-subj','/CN=localhost','-keyout','server.key','-out','server.csr')
 (pki/'ext').write_text('subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\nextendedKeyUsage=serverAuth\n')
 ssl('x509','-req','-in','server.csr','-CA','ca.pem','-CAkey','ca.key','-CAcreateserial','-days','1','-out','server.pem','-extfile','ext')
 api=FakeApi(str(pki/'server.pem'),str(pki/'server.key'),fakekey)
 cli=Path(os.environ.get('DEEPSEEK_TEST_BINARY',str(ROOT/'local/ai-apps/build-host/deepseek-cli')))
 def args(mode):
  work=tmp/mode;work.mkdir(mode=0o700,exist_ok=True);api.reset('agent');api.mode=mode
  return work,[str(cli),'--agent','--workspace',str(work),'--key-file',str(key),'--ca-file',str(pki/'ca.pem'),'--api-url',api.url(),'--timeout','5','--control','none']
 def run(mode,more=()):
  work,argv=args(mode);r=subprocess.run([*argv,'--once','Do the test',*more],capture_output=True,text=True,timeout=15)
  (OUT/(mode+'.log')).write_text(r.stdout+r.stderr);return work,r
 try:
  work,r=run('basic');check('Ni Hao cow greets at opening','Ni Hao!' in r.stdout and '^__^' in r.stdout)
  check('tool loop finishes',r.returncode==0 and 'AGENT_TEST_DONE' in r.stdout and len(api.requests)==2)
  check('file write exact UTF-8',(work/'hello.txt').read_text()=='Ni Hao caf\u00e9\n' and (work/'hello.txt').stat().st_mode&0o777==0o600)
  b=api.requests[1]['body'];results=b['messages'][-1]['content']
  check('tool schema advertised',len(b['tools'])==13)
  check('results preserve IDs and order',[x['tool_use_id'] for x in results]==['w','r','u'])
  check('read result exact',results[1]['content']=='Ni Hao caf\u00e9\n')
  check('command real output and exit','Linux' in results[2]['content'] and 'exit=0' in results[2]['content'])
  check('assistant tool content unchanged',b['messages'][-2]['content'][0]['input']['text']=='Ni Hao caf\u00e9\n')
  work=tmp/'paths';work.mkdir(mode=0o700);secret=tmp/'secret';secret.write_text('OUTSIDE_PRIVATE_FIXTURE')
  (work/'link').symlink_to(secret);(work/'linked').symlink_to(tmp,target_is_directory=True);os.link(secret,work/'hardlink')
  work,r=run('paths');results=api.requests[-1]['body']['messages'][-1]['content']
  check('path and command escape attempts rejected',r.returncode==0 and all(x.get('is_error') for x in results))
  check('outside data never sent','OUTSIDE_PRIVATE_FIXTURE' not in json.dumps(api.requests) and not (tmp/'file').exists())
  work=tmp/'coding';work.mkdir(mode=0o700);(work/'code.txt').write_text('prior');(work/'code.txt').chmod(0o640)
  work,r=run('coding');results=api.requests[-1]['body']['messages'][-1]['content']
  check('real shell stdin and UTF8',r.returncode==0 and 'INPUT_OK' in results[0]['content'] and 'caf\u00e9' in results[0]['content'])
  check('edit permissions preserved',(work/'code.txt').stat().st_mode&0o777==0o640)
  check('exact edit and missing-match refusal',(work/'code.txt').read_text()=='new value\n' and results[5].get('is_error'))
  check('file find and literal search','code.txt' in results[2]['content'] and 'code.txt:1:' in results[3]['content'])
  check('system inspector reads real kernel','Linux' in results[4]['content'])
  check('ranged read returns continuation',results[6]['content'].startswith('val') and 'next_offset=7' in results[6]['content'])
  work,r=run('jobs');results=api.requests[-1]['body']['messages'][-1]['content']
  check('background output visible while running','state=running' in results[2]['content'] and 'JOB_READY' in results[2]['content'])
  check('background cancellation retained','cancelled=1' in results[3]['content'] and 'state=finished' in results[4]['content'])
  work,r=run('shelltimeout');results=api.requests[-1]['body']['messages'][-1]['content']
  check('shell timeout handles descendants',r.returncode==0 and results[0].get('is_error') and 'timeout=1' in results[0]['content'])
  check('timeout descendant reaped',not Path('/proc', (work/'descendant.pid').read_text().strip()).exists())
  work,r=run('jobexit');check('CLI exit cleans unfinished background job',r.returncode==0 and not Path('/proc',(work/'descendant.pid').read_text().strip()).exists())
  work,r=run('ambiguous');check('ambiguous edit leaves file unchanged',(work/'ambiguous.txt').read_text()=='same same' and api.requests[-1]['body']['messages'][-1]['content'][1].get('is_error'))
  work,r=run('directory');results=api.requests[-1]['body']['messages'][-1]['content']
  check('directory and file utility work',r.returncode==0 and (work/'notes/a.txt').read_text()=='abc' and 'a.txt' in results[2]['content'] and '3' in results[3]['content'])
  work,r=run('timeout');results=api.requests[-1]['body']['messages'][-1]['content']
  check('command timeout returned to model',r.returncode==0 and results[0].get('is_error') and 'timeout=1' in results[0]['content'])
  work,r=run('duplicate');check('duplicate batch executes no files',r.returncode==1 and not (work/'should-not-exist').exists() and len(api.requests)==1)
  work,r=run('limit',['--max-steps','2']);check('step budget stops agent',r.returncode==1 and len(api.requests)==2)
  work,argv=args('cancel');sock=tmp/'control';argv[argv.index('none')]=str(sock)
  log=(OUT/'cancel.log').open('w');p=subprocess.Popen([*argv,'--no-stdin','--max-seconds','30'],stdout=log,stderr=subprocess.STDOUT)
  try:
   end=time.monotonic()+5
   while not sock.exists() and time.monotonic()<end:time.sleep(.02)
   def req(op,payload=b''):return SocketTransport(str(sock),timeout=2).request(op,0,payload)
   req(2,b'Sleep please');end=time.monotonic()+6
   while time.monotonic()<end:
    status=parse_kv(req(1)[1])
    if int(status['command_pid']):break
    time.sleep(.02)
   pid=int(status['command_pid']);check('command runs asynchronously',pid>0)
   check('busy while tool runs',req(2,b'other')[0]==5)
   check('cancel acknowledged',req(4)[0]==0)
   status=parse_kv(req(1)[1]);check('cancel reaps command and rolls back history',status['busy']=='0' and status['turns']=='0' and not Path('/proc',str(pid)).exists())
  finally:p.terminate();p.wait(timeout=5);log.close()
  check('cancel socket cleaned',not sock.exists())
  work,argv=args('idlejob');sock=tmp/'idle-control';argv[argv.index('none')]=str(sock)
  log=(OUT/'idlejob.log').open('w');p=subprocess.Popen([*argv,'--no-stdin'],stdout=log,stderr=subprocess.STDOUT)
  try:
   end=time.monotonic()+5
   while not sock.exists() and time.monotonic()<end:time.sleep(.02)
   req(2,b'Start the idle job');end=time.monotonic()+5
   while time.monotonic()<end:
    if (work/'job.pid').exists() and parse_kv(req(1)[1])['busy']=='0':break
    time.sleep(.02)
   time.sleep(.6)
   check('background deadline runs while model idle',(work/'job.pid').exists() and not Path('/proc',(work/'job.pid').read_text().strip()).exists())
   req(2,b'Read the finished job');end=time.monotonic()+5
   while time.monotonic()<end:
    if len(api.requests)>=4 and parse_kv(req(1)[1])['busy']=='0':break
    time.sleep(.02)
   result=api.requests[-1]['body']['messages'][-1]['content'][0]['content']
   check('finished job retains timeout result','state=finished' in result and 'timeout=1' in result)
  finally:p.terminate();p.wait(timeout=5);log.close()
  check('fake key absent from logs',all(fakekey not in p.read_text(errors='replace') for p in OUT.rglob('*.log')))
 finally:api.stop()
print('RESULT',OUT,len(checks),'checks',flush=True)
