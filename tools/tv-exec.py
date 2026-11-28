"""Run an explicit project command on the owner's TV; save local evidence."""
import argparse
import asyncio
from datetime import datetime, timezone
import json
from pathlib import Path
import runpy
import sys
import hashlib
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import shutil
import tempfile
import threading
from tv_session import TVSession, TVSessionBusy, command_result_ok

sys.stdout.reconfigure(encoding='utf-8', errors='replace')
context = runpy.run_path(str(Path(__file__).with_name('install-sampwn-windows.py')))


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument('--script', type=Path)
    source.add_argument('--command')
    parser.add_argument('--label', default='command')
    parser.add_argument('--artifact', type=Path, help='Serve only this artifact temporarily to the TV')
    parser.add_argument('--command-timeout', type=int, default=120,
                        help='Host-side limit in seconds for the remote command')
    args = parser.parse_args()
    if not 1 <= args.command_timeout <= 300:
        parser.error("--command-timeout must be between 1 and 300 seconds")
    command = args.script.read_text(encoding='utf-8') if args.script else args.command
    # Serialize before reserving host:8000 or opening a device session.
    with TVSession(context['ROOT'] / 'local/tv-transport', args.label):
        with tempfile.TemporaryDirectory(prefix='tv-artifact-') as staging:
            server = None
            if args.artifact:
                artifact = args.artifact.resolve()
                shutil.copyfile(artifact, Path(staging) / 'artifact')
                digest = hashlib.sha256(artifact.read_bytes()).hexdigest()
                server = ThreadingHTTPServer((context['HOST'], 8000),
                    partial(SimpleHTTPRequestHandler, directory=staging))
                threading.Thread(target=server.serve_forever, daemon=True).start()
                command = command.replace('__ARTIFACT_URL__', f"http://{context['HOST']}:8000/artifact")
                command = command.replace('__ARTIFACT_SHA256__', digest)
            try:
                result = await context['probe'](context['TV'], callback_host=context['HOST'], runtime='3.1',
                    sdb_timeout=30, accept_timeout=30, command_timeout=args.command_timeout,
                    commands=(command,))
            finally:
                if server:
                    server.shutdown()
                    server.server_close()
    label = ''.join(c for c in args.label if c.isalnum() or c in '-_')
    directory = context['ROOT'] / 'local/evidence'
    directory.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    output = directory / f'{stamp}-{label}.json'
    output.write_text(json.dumps(result, indent=2), encoding='utf-8')
    for item in result.get('commands', []):
        print(item['stdout'])
        print(item['stderr'], file=sys.stderr)
        print('Remote exit:', item['exit_code'], 'timeout:', item['timed_out'])
    print('Evidence:', output)
    if not result.get('commands'):
        print('No command result was received; this is a failed execution.', file=sys.stderr)
    return 0 if command_result_ok(result) else 1


if __name__ == '__main__':
    try:
        raise SystemExit(asyncio.run(main()))
    except TVSessionBusy as error:
        print(str(error), file=sys.stderr)
        raise SystemExit(3)
