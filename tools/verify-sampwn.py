"""Read installed SamPwn status through a temporary authenticated root session."""
import asyncio
import json
from pathlib import Path
import runpy

context = runpy.run_path(str(Path(__file__).with_name('install-sampwn-windows.py')))


async def main():
    result = await context['root_commands']([
        'curl -fsS --max-time 5 http://127.0.0.1:2324/status',
        'cmp /opt/etc/parseinfo.orig.sh /opt/etc/parseinfo.sh >/dev/null; '
        'test -f /opt/etc/parseinfo.orig.sh && cat /opt/etc/sampwn/shell.state && '
        'systemctl is-active sampwn.service; cat /etc/prd_info.ini',
    ])
    (context['STATE'] / 'verification.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    for command in result['commands']:
        print(command['stdout'])
    status = json.loads(result['commands'][0]['stdout'])
    assert status.get('ok') and status.get('hook') and status.get('widget'), status
    assert status.get('shell') is False and status.get('listening') is False, status


if __name__ == '__main__':
    asyncio.run(main())
