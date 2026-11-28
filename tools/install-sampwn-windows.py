"""Windows host adapter using SamPwn's original TV-side install command.

Backs up the original boot hook, installs the widget using Samsung's CLI,
serves only deployment artifacts, and runs upstream's unchanged remote logic.
Does not flash firmware or change the Windows firewall.
"""
import asyncio
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import threading
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'vendor/SamPwn'
SDK = ROOT / 'local/tizen-studio/data'
TV = '192.168.1.66'
HOST = '192.168.1.134'
STATE = ROOT / 'local/tv-backup'
sys.path.insert(0, str(SOURCE / 'vendor/samsung_tv_root/src'))
os.environ['SDB'] = str(SDK / 'tools/sdb.exe')
os.environ['PATH'] = r'C:\Program Files\Git\usr\bin;' + os.environ['PATH']
os.environ['SAMSUNG_TV_ROOT_COMMON31_PAYLOAD_DIRECTORY'] = str(SOURCE / 'vendor/payloads/common31')
os.environ['SAMSUNG_TV_ROOT_COMMON_PAYLOAD_DIRECTORY'] = str(SOURCE / 'vendor/payloads/common')
from samsung_tv_root.archive_root import probe


async def root_commands(commands):
    result = await probe(TV, callback_host=HOST, runtime='3.1', sdb_timeout=30,
                         accept_timeout=30, command_timeout=120, commands=tuple(commands))
    for command in result.get('commands', []):
        if command['exit_code'] != 0 or command['timed_out']:
            raise RuntimeError(json.dumps(command))
    return result


def cli(*args, cwd=None):
    subprocess.run([str(SDK / 'tools/ide/bin/tizen.bat'), *args], cwd=cwd,
                   check=True)


class Handler(SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        print('Artifact request:', format % args, flush=True)


async def main():
    STATE.mkdir(parents=True, exist_ok=True)
    print('Reading original boot hook and firmware identity through temporary root.', flush=True)
    original = await root_commands([
        'cat /opt/etc/parseinfo.sh',
        'cat /proc/version; cat /etc/info.ini 2>/dev/null; true',
    ])
    hook = original['commands'][0]['stdout']
    if not hook.strip() or 'SamPwn boot hook' in hook:
        raise RuntimeError('Expected an original non-SamPwn boot hook; stopping for inspection.')
    backup = STATE / 'parseinfo.original.sh'
    if backup.exists() and backup.read_text(encoding='utf-8') != hook:
        raise RuntimeError('Existing local boot-hook backup differs; stopping without overwriting it.')
    with backup.open('w', encoding='utf-8', newline='\n') as stream:
        stream.write(hook)
    (STATE / 'preinstall-evidence.json').write_text(json.dumps(original, indent=2), encoding='utf-8')
    print('Original hook saved locally. Installing SamPwn widget.', flush=True)
    cli('install', '-n', 'SamPwn.wgt', '-s', TV + ':26101', '--', '.', cwd=SOURCE / 'app')

    with tempfile.TemporaryDirectory(prefix='sampwn-', dir=ROOT / 'local') as temporary:
        stage = Path(temporary)
        values = {'SHELL_STATE': 'off', 'SHOW': '0'}
        for runtime, suffix in [('net31', '31'), ('net60', '60')]:
            (stage / runtime).mkdir()
            for filename, variable in [('SampwnSrv.dll', 'DLL'), ('SampwnSrv.deps.json', 'DEPS'),
                                       ('SampwnSrv.runtimeconfig.json', 'RT')]:
                source = SOURCE / 'dist/srv' / runtime / filename
                shutil.copyfile(source, stage / runtime / filename)
                values[f'SHA{suffix}_{variable}'] = hashlib.sha256(source.read_bytes()).hexdigest()
        hook_source = SOURCE / 'boothook/parseinfo.sh'
        shutil.copyfile(hook_source, stage / 'parseinfo.sh')
        values['HOOK_SHA'] = hashlib.sha256(hook_source.read_bytes()).hexdigest()
        server = ThreadingHTTPServer((HOST, 8000), partial(Handler, directory=str(stage)))
        values['HOST_IP'] = HOST
        values['PORT'] = str(server.server_port)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            text = (SOURCE / 'install.sh').read_text(encoding='utf-8')
            remote = text.split('REMOTE_INSTALL=$(cat <<EOF\n', 1)[1].split('\nEOF\n)', 1)[0]
            def expand(match):
                name = match.group(1)
                if name not in values:
                    raise RuntimeError('Unrecognized upstream installer variable: ' + name)
                return values[name]
            remote = re.sub(r'(?<!\\)\$([A-Z][A-Z0-9_]*)', expand, remote)
            remote = remote.replace('\\$', '$')
            # Avoid ambiguous printf escape handling in the root command transport.
            remote = remote.replace("printf 'off\\n'", 'echo off')
            (STATE / 'remote-install.sh').write_text(remote, encoding='utf-8')
            print('Installing persistent service with LAN shells disabled.', flush=True)
            result = await root_commands([remote])
            (STATE / 'install-evidence.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
            output = result['commands'][0]['stdout']
            print(output, flush=True)
            if 'SAMPWN_INSTALL_OK' not in output:
                raise RuntimeError('TV did not return the installation success marker.')
        finally:
            server.shutdown()
            server.server_close()
    await asyncio.sleep(4)
    cli('run', '-p', 'sampwnroot.dashboard', '-s', TV + ':26101')
    print('SamPwn installed. Cold-boot persistence still needs verification.', flush=True)


if __name__ == '__main__':
    asyncio.run(main())
