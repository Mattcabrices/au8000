"""Package the tested native UI and bootstrap tools; installs no services."""
import hashlib
import io
import json
import re
import subprocess
from pathlib import Path
import tarfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'local/build'
OUT.mkdir(parents=True, exist_ok=True)
TOOLS = ROOT / 'tools'


from userspace_sources import source_hashes as collect_source_hashes


def source_hashes():
    sources = collect_source_hashes(TOOLS / "tvui-prototype.c", ROOT)
    sources.update(collect_source_hashes(TOOLS / "app-control/au8000-ctl.c", ROOT))
    return dict(sorted(sources.items()))


# Compile the exact sources whose hashes are recorded; reject concurrent edits.
sources = source_hashes()
compiler = ROOT / 'local/toolchains/zig-0.17.1/zig'
def wsl_path(path):
    path = path.resolve()
    return '/mnt/' + path.drive[0].lower() + path.as_posix()[2:]

for source, binary in [('tvui-prototype.c', 'tvui-prototype'),
                       ('app-control/au8000-ctl.c', 'au8000-ctl')]:
    subprocess.run(['wsl', '-d', 'archlinux', '--exec', wsl_path(compiler), 'cc',
        '-target', 'arm-linux-musleabihf', '-static', '-O2',
        wsl_path(TOOLS / source), '-o', wsl_path(OUT / binary)], check=True)
if sources != source_hashes():
    raise SystemExit('UI source changed during compilation; rebuild after edits finish.')

FILES = {
    'bin/tvui': ROOT / 'local/build/tvui-prototype',
    'bin/au8000-ctl': ROOT / 'local/build/au8000-ctl',
    'bin/busybox.static': ROOT / 'local/downloads/busybox.static',
}
loader = ROOT / 'vendor/SamPwn/vendor/tizenhbc/dist/hbc-srv/elf-run'
for name in ('elf-run.dll', 'elf-run.deps.json', 'elf-run.runtimeconfig.json'):
    FILES['runtime/' + name] = loader / name

manifest = {
    'name': 'AU8000 bootstrap userspace',
    'version': '0.18',
    'architecture': 'ARMv7 Linux musl static',
    'kernel_target': '4.1.10',
    'capabilities': ['local-control-v1', 'headless-session', 'explicit-settings', 'native-cli-catalog', 'native-gui-catalog', 'system-network-snapshots', 'files-workspace', 'opt-in-evdev-fallback', 'captured-remote-selector', 'gui-input-handoff', 'supervised-gui-apps', 'session-app-shortcut-filter', 'focus-aware-input', 'bounded-gui-cancel', 'optional-session-expiry', 'mic-key-routing'],
    'runtime': 'stock dotnet 3.1 plus pinned TizenHBC native ELF loader',
    'limits': [
        'Shares Tizen kernel and hardware services; no chroot or container isolation.',
        'Custom ELF programs require the managed loader; unsigned child exec remains blocked.',
        'Loader source does not match the bundled binary; binary is hash-pinned, not rebuilt.',
        'Native app catalog and read-only Files with sorting, hidden-file filters, locations, binary preview and progressive text previews up to 128 KiB; Internet uses the installed Tizen browser.',
        'Terminal app with remote command presets, PTY shell and limited ANSI/scrollback; no full-screen terminal emulation.',
        'Standard xdg-shell plus legacy Samsung wl_shell; fixed 1920x1080 layout and two shared-memory buffers.',
        'Explicit local Unix control socket, bounded optional headless session and data-only --config settings.',
        'No autostart, replacement init, or persistent background daemon.'
    ],
    'source_sha256': sources,
    'compiler': 'zig 0.17.1 cc -target arm-linux-musleabihf -static -O2',
    'files': {name: {'sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
                     'size': path.stat().st_size} for name, path in FILES.items()}
}
payloads = {name: path.read_bytes() for name, path in FILES.items()}
manifest['files'] = {name: {'sha256': hashlib.sha256(data).hexdigest(), 'size': len(data)}
                     for name, data in payloads.items()}
expected_loader = 'e0ccf81720d49b0b52157c5a8453b187613b78336a429f172896c5d5a0acc046'
if manifest['files']['runtime/elf-run.dll']['sha256'] != expected_loader:
    raise SystemExit('Loader differs from the pinned, tested binary.')
encoded = (json.dumps(manifest, indent=2) + chr(10)).encode()
release = manifest['version'] + '-' + hashlib.sha256(encoded).hexdigest()[:12]
package = OUT / ('au8000-userspace-' + release + '.tar')
with tarfile.open(package, 'w') as archive:
    for name, content in payloads.items():
        item = tarfile.TarInfo(name)
        item.size, item.mode, item.mtime = len(content), 0o755 if name.startswith('bin/') else 0o644, 1767225600
        archive.addfile(item, io.BytesIO(content))
    checksums = ''.join(value['sha256'] + '  ' + name + chr(10)
                        for name, value in manifest['files'].items()).encode()
    item = tarfile.TarInfo('SHA256SUMS')
    item.size, item.mode, item.mtime = len(checksums), 0o644, 1767225600
    archive.addfile(item, io.BytesIO(checksums))
    item = tarfile.TarInfo('manifest.json')
    item.size, item.mode, item.mtime = len(encoded), 0o644, 1767225600
    archive.addfile(item, io.BytesIO(encoded))
(OUT / 'userspace-manifest.json').write_bytes(encoded)
(OUT / 'userspace-release.txt').write_text(release)
print(package)
print('SHA256:', hashlib.sha256(package.read_bytes()).hexdigest())
print('Release:', release)
