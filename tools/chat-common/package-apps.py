"""Build verified GUI and CLI packages from the already compiled ARM binaries."""
import hashlib,json,subprocess,sys
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
common=['tools/claude-app/claude-core.c','tools/claude-app/claude-core.h','tools/chat-common/control.h','tools/app-control/appctl.h']
apps=[('claude','Claude','gui','local/ai-apps/claude-arm/claude-app',['tools/claude-app/claude-app.c','tools/claude-app/claude-net.zig','tools/claude-app/build.sh','tools/gui-app-sdk/auwl.c','tools/gui-app-sdk/auwl.h'],'Native Claude chat GUI; PC text input, no on-screen keyboard.'),('deepseek','DeepSeek','cli','local/ai-apps/build-arm/deepseek-cli',['tools/ai-cli/deepseek-cli.c','tools/ai-cli/deepseek-net.zig','tools/ai-cli/build.sh','tools/ai-cli/agent.h','tools/ai-cli/coding-tools.h','tools/ai-cli/agent-tools.json'],'Ni Hao! Native DeepSeek agent with coding tools, shell and background jobs.')]
out=ROOT/'local/ai-apps/packages';out.mkdir(parents=True,exist_ok=True)
manifest={}
for aid,name,kind,binary,sources,description in apps:
 version='0.1.1' if aid=='claude' else '0.3.0'
 args=[sys.executable,str(ROOT/'tools/app-packages/au_pkg.py'),'build','--id',aid,'--name',name,'--kind',kind,'--version',version,'--binary',str(ROOT/binary),'--description',description,'--out-dir',str(out)]
 for src in common+sources:args+=['--source',str(ROOT/src)]
 for notice in ['NOTICE.txt','Zig-LICENSE']:args+=['--license',str(ROOT/'local/ai-apps'/notice)]
 args+=['--compiler-command','Zig 0.17.1: build.sh arm-linux-musleabihf OUT; final C link -static -O1 -Wall -Werror; Claude -mcpu=cortex_a15']
 subprocess.run(args,check=True,cwd=ROOT)
 package=out/(aid+'-'+version+'.tar')
 subprocess.run([sys.executable,str(ROOT/'tools/app-packages/au_pkg.py'),'verify',str(package)],check=True,cwd=ROOT)
 paths=[binary,*common,*sources]
 manifest[aid]={'package':str(package.relative_to(ROOT)),'package_sha256':hashlib.sha256(package.read_bytes()).hexdigest(),'files':{p:hashlib.sha256((ROOT/p).read_bytes()).hexdigest() for p in paths}}
(out/'release.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
