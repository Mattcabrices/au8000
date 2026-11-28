"""Send text directly to a native chat app on the TV, never to a terminal shell."""
import argparse,subprocess,sys
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
def main(argv=None):
 p=argparse.ArgumentParser(description=__doc__)
 p.add_argument('provider',choices=['claude','deepseek'])
 p.add_argument('--dry-run',action='store_true')
 sub=p.add_subparsers(dest='action',required=True)
 send=sub.add_parser('send');source=send.add_mutually_exclusive_group(required=True)
 source.add_argument('--text');source.add_argument('--file',type=Path)
 for verb in ['status','output','cancel','new','retry','reload-key','website','quit']:sub.add_parser(verb)
 a=p.parse_args(argv)
 if a.action=='retry' and a.provider!='deepseek':p.error('retry is currently available for DeepSeek only; resubmit Claude text explicitly')
 args=[sys.executable,str(ROOT/'tools/app-control/appctl.py'),'--tv','--socket','/tmp/au8000-'+a.provider+'-0/control']
 if a.dry_run:args+=['--dry-run']
 if a.action=='send':
  try:
   text=a.file.read_bytes() if a.file else a.text.encode('utf-8')
   text.decode('utf-8')
  except (OSError,UnicodeError) as error:p.error(str(error))
  if not text.strip() or len(text)>1500 or b'\0' in text:p.error('text must be 1..1500 UTF-8 bytes, nonblank and without NUL')
  # appctl hex-encodes data before the TV shell transport.
  args+=['command',text.decode('utf-8')]
 elif a.action in ['status','output']:args+=[a.action]
 elif a.action=='cancel':args+=['interrupt']
 else:args+=['app',a.action]
 return subprocess.call(args,cwd=ROOT)
if __name__=='__main__':raise SystemExit(main())
