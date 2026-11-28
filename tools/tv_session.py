"""Cross-process serialization for the project's existing TV management transport."""
from datetime import datetime, timezone
import errno
import json
import os
from pathlib import Path
import time

class TVSessionBusy(RuntimeError):
    pass

class TVSession:
    def __init__(self, directory, label, timeout=30):
        self.directory=Path(directory)
        self.label=label
        self.timeout=timeout
        self.file=None

    def __enter__(self):
        self.directory.mkdir(parents=True,exist_ok=True)
        self.file=(self.directory/'transport.lock').open('a+b')
        self.file.seek(0,2)
        if self.file.tell()==0:
            self.file.write(b'\0'); self.file.flush()
        deadline=time.monotonic()+self.timeout
        while True:
            try:
                self.file.seek(0)
                if os.name=='nt':
                    import msvcrt
                    msvcrt.locking(self.file.fileno(),msvcrt.LK_NBLCK,1)
                else:
                    import fcntl
                    fcntl.flock(self.file.fileno(),fcntl.LOCK_EX|fcntl.LOCK_NB)
                break
            except OSError as error:
                if error.errno not in (errno.EACCES,errno.EAGAIN,errno.EDEADLK):
                    self.file.close(); self.file=None
                    raise
                if time.monotonic()>=deadline:
                    self.file.close(); self.file=None
                    raise TVSessionBusy('Another project command is using the TV transport; no command was sent.')
                time.sleep(0.1)
        self.metadata=self.directory/'transport-owner.json'
        self.record={'pid':os.getpid(),'label':self.label,'started_utc':datetime.now(timezone.utc).isoformat(),'state':'held'}
        try:
            self.metadata.write_text(json.dumps(self.record,indent=2)+'\n',encoding='utf-8')
        except BaseException:
            self._unlock()
            raise
        return self

    def _unlock(self):
        if self.file is None:
            return
        try:
            self.file.seek(0)
            if os.name=='nt':
                import msvcrt
                msvcrt.locking(self.file.fileno(),msvcrt.LK_UNLCK,1)
            else:
                import fcntl
                fcntl.flock(self.file.fileno(),fcntl.LOCK_UN)
        finally:
            self.file.close(); self.file=None

    def __exit__(self,kind,value,traceback):
        try:
            self.record['state']='released'
            self.record['released_utc']=datetime.now(timezone.utc).isoformat()
            self.metadata.write_text(json.dumps(self.record,indent=2)+'\n',encoding='utf-8')
        finally:
            self._unlock()
        return False

def command_result_ok(result):
    """A transport call sends exactly one command; empty output is not success."""
    commands=result.get('commands')
    return (isinstance(commands,list) and len(commands)==1 and
            isinstance(commands[0],dict) and commands[0].get('exit_code')==0 and
            commands[0].get('timed_out') is False)
