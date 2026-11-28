"""Generate a bounded, offline-only TV smoke script from installed chat records."""
import hashlib,json,re,shlex
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
registry=json.loads((ROOT/'local/native-apps.json').read_text(encoding='utf-8'))['apps']
release=(ROOT/'local/build/userspace-installed-release.txt').read_text().strip()
if not re.fullmatch(r'0[.][0-9]+-[0-9a-f]{12}',release):raise ValueError('bad release')
base='/opt/usr/local/au8000/releases/'+release
script='''#!/bin/sh
set -eu
umask 077
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1
LOADER=@LOADER@
CTL=@CTL@
CLAUDE=@CLAUDE@
DEEPSEEK=@DEEPSEEK@
echo '@LOADERSHA@  @LOADERPATH@' | sha256sum -c -
echo '@CLAUDESHA@  @CLAUDEPATH@' | sha256sum -c -
echo '@DEEPSEEKSHA@  @DEEPSEEKPATH@' | sha256sum -c -
WORK=$(mktemp -d /tmp/au8000-chat-smoke.XXXXXX)
APP_PID=
cleanup() {
 if [ -n "$APP_PID" ]; then kill "$APP_PID" 2>/dev/null || :; wait "$APP_PID" 2>/dev/null || :; fi
 rm -f "$WORK/control" "$WORK/cli.log" "$WORK/status" "$WORK/output" "$WORK/claude.ppm"
 rmdir "$WORK" 2>/dev/null || :
}
trap cleanup EXIT HUP INT TERM
/usr/bin/dotnet "$LOADER" "$CLAUDE" --demo --render-ppm "$WORK/claude.ppm"
[ -s "$WORK/claude.ppm" ]
echo 'PASS GUI ARM offline render'
/usr/bin/dotnet "$LOADER" "$DEEPSEEK" --demo --no-stdin --control "$WORK/control" --max-seconds 30 --demo-delay-ms 700 > "$WORK/cli.log" 2>&1 &
APP_PID=$!
i=0
while [ ! -S "$WORK/control" ]; do i=$((i+1)); [ "$i" -le 100 ]; kill -0 "$APP_PID"; sleep 0.1; done
ctl() { /usr/bin/dotnet "$LOADER" "$CTL" --socket "$WORK/control" --timeout 3 "$@"; }
ctl --status > "$WORK/status"
grep -q 'provider=deepseek' "$WORK/status"
grep -q 'demo=1' "$WORK/status"
echo 'PASS CLI control status'
ctl --command-hex @PROMPTHEX@
i=0
while :; do ctl --status > "$WORK/status"; if grep -q 'replies=1' "$WORK/status"; then break; fi; i=$((i+1)); [ "$i" -le 15 ]; sleep 0.2; done
ctl --output > "$WORK/output"
cat "$WORK/output"
grep -Fq 'Demo reply 1: TV literal $(uname) `id`' "$WORK/output"
echo 'PASS literal PC-to-chat submission and output'
ctl --command-hex 63616e63656c2074686973
ctl --interrupt
ctl --status > "$WORK/status"
grep -q 'busy=0' "$WORK/status"
grep -q 'turns=2' "$WORK/status"
echo 'PASS cancellation and history rollback'
ctl --app quit
wait "$APP_PID"
APP_PID=
[ ! -e "$WORK/control" ]
echo 'PASS graceful exit and socket cleanup'
cat "$WORK/cli.log"
echo 'CHAT_SMOKE_OK'
'''
values={'LOADER':shlex.quote(base+'/runtime/elf-run.dll'),'CTL':shlex.quote(base+'/bin/au8000-ctl'),'LOADERPATH':base+'/runtime/elf-run.dll','LOADERSHA':'e0ccf81720d49b0b52157c5a8453b187613b78336a429f172896c5d5a0acc046','PROMPTHEX':b'TV literal $(uname) `id`'.hex()}
for aid in ('claude','deepseek'):
 record=registry[aid];entry=record['entry'];digest=record['entry_sha256']
 if not entry.startswith('/opt/usr/local/au8000/apps/packages/') or not re.fullmatch('[a-f0-9]{64}',digest):raise ValueError('bad record')
 values[aid.upper()]=shlex.quote(entry);values[aid.upper()+'PATH']=entry;values[aid.upper()+'SHA']=digest
for k,v in values.items():script=script.replace('@'+k+'@',v)
path=ROOT/'local/ai-apps/tv-smoke.sh';path.write_text(script,encoding='utf-8',newline='\n')
print(path,hashlib.sha256(path.read_bytes()).hexdigest())
