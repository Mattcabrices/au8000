"""Read service diagnostics; no service changes."""
import asyncio
import json
from pathlib import Path
import runpy

context = runpy.run_path(str(Path(__file__).with_name('install-sampwn-windows.py')))


async def main():
    result = await context['probe'](context['TV'], callback_host=context['HOST'], runtime='3.1',
        sdb_timeout=30, accept_timeout=30, commands=(
            'systemctl status sampwn.service --no-pager; cat /opt/etc/sampwn/shell.state; '
            'tail -n 25 /opt/etc/sampwn/sampwn.log; '
            'journalctl -u sampwn.service -n 15 --no-pager; true',
        ))
    (context['STATE'] / 'diagnostics.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    for command in result.get('commands', []):
        print(json.dumps(command, ensure_ascii=True))


if __name__ == '__main__':
    asyncio.run(main())
