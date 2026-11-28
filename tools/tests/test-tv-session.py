"""Offline transport checks: exclusion, abandoned locks and positive command evidence."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tools'))
from tv_session import TVSession, TVSessionBusy, command_result_ok

if len(sys.argv)>1:
    mode,directory=sys.argv[1:3]
    try:
        with TVSession(directory,mode,timeout=0.35):
            if mode=='crash':
                os._exit(0)  # the OS must release the lock even without __exit__
            print('ACQUIRED',flush=True)
            raise SystemExit(0)
    except TVSessionBusy:
        print('BUSY_NO_COMMAND',flush=True)
        raise SystemExit(73)

assert command_result_ok({'commands':[{'exit_code':0,'timed_out':False}]})
for result in ({},{'commands':[]},{'commands':None},
               {'commands':[{'exit_code':0}]},
               {'commands':[{'exit_code':0,'timed_out':True}]},
               {'commands':[{'exit_code':1,'timed_out':False}]},
               {'commands':[{'exit_code':None,'timed_out':False}]},
               {'commands':[{'exit_code':0,'timed_out':False}]*2}):
    assert not command_result_ok(result),result
print('COMMAND_EVIDENCE_OK')
directory=ROOT/'local/transport-tests'
directory.mkdir(parents=True,exist_ok=True)
with tempfile.TemporaryDirectory(prefix='lock-',dir=directory) as temporary:
    command=[sys.executable,str(Path(__file__).resolve())]
    with TVSession(temporary,'parent',timeout=1):
        result=subprocess.run(command+['try',temporary],capture_output=True,text=True,timeout=5)
        assert result.returncode==73 and 'BUSY_NO_COMMAND' in result.stdout,result
    result=subprocess.run(command+['try',temporary],capture_output=True,text=True,timeout=5)
    assert result.returncode==0 and 'ACQUIRED' in result.stdout,result
    result=subprocess.run(command+['crash',temporary],capture_output=True,text=True,timeout=5)
    assert result.returncode==0,result
    with TVSession(temporary,'after-abandoned',timeout=1):
        pass
print('PROCESS_EXCLUSION_OK')
print('ABANDONED_LOCK_RECOVERY_OK')
