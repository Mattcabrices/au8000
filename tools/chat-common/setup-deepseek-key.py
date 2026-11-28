"""Private DeepSeek key entry. Transfers over pinned HTTPS; never logs the key."""
from pathlib import Path
import datetime,hashlib,http.server,json,re,ssl,subprocess,sys,tempfile,threading
ROOT=Path(__file__).resolve().parents[2]
HOST='192.168.1.134';TV='192.168.1.66'
OPENSSL=Path('C:/Program Files/Git/usr/bin/openssl.exe')
class KeyServer(http.server.ThreadingHTTPServer):
 daemon_threads=True
 def __init__(self,address,secret,allowed):
  self.secret=secret;self.allowed=allowed;self.lock=threading.Lock();self.delivered=False
  super().__init__(address,KeyHandler)
class KeyHandler(http.server.BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_GET(self):
  with self.server.lock:
   if self.client_address[0]!=self.server.allowed or self.path!='/key' or self.server.delivered:
    self.send_error(403);return
   self.send_response(200);self.send_header('Content-Type','application/octet-stream')
   self.send_header('Content-Length',str(len(self.server.secret)));self.send_header('Cache-Control','no-store');self.end_headers()
   self.wfile.write(self.server.secret);self.server.delivered=True

def provision(secret):
 if not re.fullmatch(rb'[A-Za-z0-9_-]{1,256}',secret):raise ValueError('Key format does not match the TV client. Check for spaces or extra text.')
 reg=json.loads((ROOT/'local/native-apps.json').read_text(encoding='utf-8'))['apps']['deepseek']
 release=(ROOT/'local/build/userspace-installed-release.txt').read_text().strip()
 if not re.fullmatch(r'0[.][0-9]+-[0-9a-f]{12}',release):raise RuntimeError('Invalid selected runtime.')
 entry=reg['entry'];digest=reg['entry_sha256']
 if not re.fullmatch(r'/opt/usr/local/au8000/apps/packages/deepseek-[A-Za-z0-9.-]+/bin/deepseek',entry) or not re.fullmatch('[a-f0-9]{64}',digest):raise RuntimeError('Invalid installed app record.')
 with tempfile.TemporaryDirectory(prefix='au8000-private-key-') as td:
  td=Path(td);cert=td/'server.pem';tlskey=td/'tls-key.pem'
  subprocess.run([str(OPENSSL),'req','-x509','-newkey','ec','-pkeyopt','ec_paramgen_curve:P-256','-nodes','-days','1','-subj','/CN=AU8000 private key setup','-addext','subjectAltName=IP:'+HOST,'-keyout',str(tlskey),'-out',str(cert)],check=True,capture_output=True)
  context=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER);context.minimum_version=ssl.TLSVersion.TLSv1_2;context.load_cert_chain(cert,tlskey)
  server=KeyServer((HOST,8000),secret,TV);server.socket=context.wrap_socket(server.socket,server_side=True)
  thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
  loader='/opt/usr/local/au8000/releases/'+release+'/runtime/elf-run.dll'
  script='''set -eu
umask 077
DIR=/opt/usr/local/au8000/config/deepseek
[ ! -L /opt/usr/local/au8000/config ] && [ ! -L "$DIR" ]
mkdir -p "$DIR"
chmod 0700 "$DIR"
CA=$(mktemp /tmp/au8000-key-ca.XXXXXX)
TMP=$(mktemp "$DIR/.api-key.XXXXXX")
cleanup() { rm -f "$CA"; if [ -n "$TMP" ]; then rm -f "$TMP"; fi; }
trap cleanup EXIT
cat > "$CA" <<'PUBLIC_CERTIFICATE'
'''+cert.read_text(encoding='ascii')+'''PUBLIC_CERTIFICATE
curl --fail --silent --show-error --connect-timeout 8 --max-time 20 --cacert "$CA" https://'''+HOST+''':8000/key > "$TMP"
chmod 0600 "$TMP"
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
echo "e0ccf81720d49b0b52157c5a8453b187613b78336a429f172896c5d5a0acc046  '''+loader+'''" | sha256sum -c -
echo "'''+digest+'''  '''+entry+'''" | sha256sum -c -
/usr/bin/dotnet '''+loader+' '+entry+''' --key-file "$TMP" --check-key
mv -f "$TMP" "$DIR/api-key"
TMP=
echo DEEPSEEK_KEY_INSTALLED_PRIVATELY
'''
  command=td/'install.sh';command.write_text(script,encoding='utf-8',newline='\n')
  try:
   result=subprocess.run([sys.executable,str(ROOT/'tools/tv-exec.py'),'--script',str(command),'--label','deepseek-key-private-setup','--command-timeout','60'],cwd=ROOT,capture_output=True,text=True,timeout=150)
   if result.returncode or 'DEEPSEEK_KEY_INSTALLED_PRIVATELY' not in result.stdout:raise RuntimeError('TV key installation did not finish. The previous key was preserved if validation failed. Check connection or port 8000 availability.')
  finally:server.shutdown();server.server_close();server.secret=b''
 status={'installed':True,'key_printed':False,'api_request_made':False,'utc':datetime.datetime.now(datetime.timezone.utc).isoformat()}
 destination=ROOT/'local/ai-apps/key-setup-status.json';destination.parent.mkdir(parents=True,exist_ok=True);destination.write_text(json.dumps(status,indent=2),encoding='utf-8')

def gui():
 import tkinter as tk
 root=tk.Tk();root.title('AU8000 — private DeepSeek key setup');root.geometry('640x225')
 tk.Label(root,text='Paste your DeepSeek API key here. It will not enter the chat or logs.',wraplength=600).pack(padx=18,pady=16)
 entry=tk.Entry(root,show='*',width=65);entry.pack(padx=18,pady=5);entry.focus_set()
 status=tk.StringVar(value='Installs the key on your TV. No API request or account top-up is performed.')
 tk.Label(root,textvariable=status,wraplength=600).pack(padx=18,pady=12)
 def done(ok,message):
  button.config(state='normal');status.set(message)
 def install():
  try:secret=entry.get().strip().encode('ascii')
  except UnicodeError:status.set('Key contains unexpected characters.');return
  entry.delete(0,'end');button.config(state='disabled');status.set('Installing privately over HTTPS...')
  def worker():
   try:provision(secret);root.after(0,lambda:done(True,'Installed and format-checked on TV. Ready for a real CLI test.'))
   except Exception as error:
    message=str(error) if isinstance(error,(ValueError,RuntimeError)) else 'Setup failed. Check TV connectivity and retry.'
    root.after(0,lambda msg=message:done(False,msg))
  threading.Thread(target=worker,daemon=True).start()
 button=tk.Button(root,text='Install key on TV',command=install);button.pack(pady=4)
 print('PRIVATE_KEY_WINDOW_OPEN',flush=True);root.mainloop()
if __name__=='__main__':
 if '--check' in sys.argv:
  compile(Path(__file__).read_text(encoding='utf-8-sig'),__file__,'exec');print('PRIVATE_SETUP_SYNTAX_OK_NO_KEY_READ')
 else:gui()
