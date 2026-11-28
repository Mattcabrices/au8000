#!/usr/bin/env python3
"""Fixture tests for au-pkg. Run inside Arch WSL:
    python3 /mnt/c/AU8000/tools/app-packages/test_au_pkg.py
Builds fixture binaries with the project Zig toolchain into local/app-packages/test-work
(wiped each run; never touches other paths). Exits non-zero on any failure.
"""
import hashlib
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
ZIG = ROOT / 'local/toolchains/zig-0.17.1/zig'
WORK = ROOT / 'local/app-packages/test-work'
sys.path.insert(0, str(HERE))
import au_pkg  # noqa: E402

RESULTS = []


def run(cmd, timeout=180):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, encoding='utf-8',
                       timeout=timeout)
    return r.returncode, r.stdout, r.stderr


def pkg(*a):
    return run([sys.executable, HERE / 'au_pkg.py', *a])


def check(name, cond, detail=''):
    RESULTS.append((name, bool(cond)))
    print(f'{"PASS" if cond else "FAIL"} {name}' + (f' -- {detail.strip()[:300]}' if detail and not cond else ''))


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def build_args(binary, out, version='1.0.0', extra=()):
    return ['build', '--id', 'hello-fixture', '--name', 'Hello Fixture', '--version', version,
            '--binary', binary, '--description', 'Provisional au-pkg fixture',
            '--source', HERE / 'fixtures/hello-arm.c', '--license', HERE / 'fixtures/LICENSE-fixture.txt',
            '--license-id', 'MIT-0', '--compiler-command', 'zig cc -target arm-linux-musleabihf -static -O2',
            '--out-dir', out, *extra]


def rewrite(src, dst, mutate):
    """Rebuild a tar member-by-member applying mutate(list_of_(TarInfo, bytes)) -> list."""
    items = []
    with tarfile.open(src, 'r:') as t:
        for ti in t:
            items.append((ti, t.extractfile(ti).read() if ti.isreg() else b''))
    items = mutate(items)
    with tarfile.open(dst, 'w', format=tarfile.GNU_FORMAT) as t:
        for ti, data in items:
            ti.size = len(data) if ti.isreg() else 0
            t.addfile(ti, io.BytesIO(data) if ti.isreg() else None)


def main():
    if WORK.exists():
        shutil.rmtree(WORK)
    WORK.mkdir(parents=True)
    src = HERE / 'fixtures/hello-arm.c'
    arm = WORK / 'hello-arm'
    host = WORK / 'hello-host'
    pie = WORK / 'hello-arm-pie'
    rc, o, e = run([ZIG, 'cc', '-target', 'arm-linux-musleabihf', '-static', '-O2', '-o', arm, src])
    check('compile ARM static fixture', rc == 0, e)
    rc, o, e = run([ZIG, 'cc', '-target', 'x86_64-linux-musl', '-static', '-O1', '-Wall', '-UNDEBUG', '-o', host, src])
    check('compile host x86_64 fixture', rc == 0, e)
    rc, o, e = run([host])
    check('host fixture runs', rc == 0 and 'fixture hello' in o, e)

    # ELF checks on real binaries
    rc, o, e = pkg('check-elf', arm)
    check('ARM static ELF accepted', rc == 0 and '"linkage": "static"' in o and 'ET_EXEC' in o, e + o)
    rc, o, e = pkg('check-elf', host)
    check('host x86_64 ELF rejected', rc == 2 and 'ELFCLASS32' in e, e)
    rc, o, e = run([ZIG, 'cc', '-target', 'arm-linux-musleabihf', '-static-pie', '-O2', '-o', pie, src])
    if rc == 0:
        rc2, o2, e2 = pkg('check-elf', pie)
        if 'ET_EXEC' in o2:
            print('NOTE: zig -static-pie produced ET_EXEC for this target; covered by synthetic ET_DYN case')
        else:
            check('real ARM static-PIE rejected as unestablished', rc2 == 2 and 'static-PIE' in e2, e2 + o2)
    else:
        print('NOTE: zig -static-pie unavailable; skipped:', e.strip()[:200])
    data = arm.read_bytes()
    etdyn = bytearray(data)
    struct.pack_into('<H', etdyn, 16, 3)
    (WORK / 'etdyn').write_bytes(bytes(etdyn))
    rc, o, e = pkg('check-elf', WORK / 'etdyn')
    check('synthetic ET_DYN (static-PIE form) rejected as unestablished', rc == 2 and 'static-PIE' in e, e)
    segtrunc = WORK / 'segtrunc'
    segtrunc.write_bytes(data[:10000])
    rc, o, e = pkg('check-elf', segtrunc)
    check('segment-truncated ARM ELF rejected', rc == 2 and 'truncated' in e, e)
    trunc = WORK / 'trunc'
    trunc.write_bytes(data[:len(data) // 3])
    rc, o, e = pkg('check-elf', trunc)
    check('truncated ARM ELF rejected', rc == 2 and 'truncated' in e, e)
    tiny = WORK / 'tiny'
    tiny.write_bytes(data[:40])
    rc, o, e = pkg('check-elf', tiny)
    check('header-truncated ELF rejected', rc == 2 and 'too short' in e, e)
    # Synthetic dynamic: retype first non-LOAD phdr as PT_INTERP pointing at an in-file string.
    b = bytearray(data)
    phoff, = struct.unpack_from('<I', b, 28)
    phnum, = struct.unpack_from('<H', b, 44)
    for i in range(phnum):
        off = phoff + 32 * i
        if struct.unpack_from('<I', b, off)[0] != 1:
            break
    else:
        off = None
    if off is not None:
        s = b.find(b'fixture')
        struct.pack_into('<III', b, off, 3, s, 0)
        struct.pack_into('<II', b, off + 16, 8, 8)
        dyn = WORK / 'dyn-synthetic'
        dyn.write_bytes(bytes(b))
        rc, o, e = pkg('check-elf', dyn)
        check('dynamic (PT_INTERP) ARM ELF rejected', rc == 2 and 'PT_INTERP' in e, e)
    # Real dynamic ARM link, if the toolchain can produce one.
    dyn_real = WORK / 'hello-arm-dyn'
    rc, o, e = run([ZIG, 'cc', '-target', 'arm-linux-musleabihf', '-dynamic', '-O2', '-o', dyn_real, src])
    if rc == 0:
        rc2, o2, e2 = pkg('check-elf', dyn_real)
        check('real ARM dynamic ELF rejected', rc2 == 2 and ('PT_INTERP' in e2 or 'DT_NEEDED' in e2), e2 + o2)
    else:
        print('NOTE: zig dynamic ARM link unavailable; synthetic case only:', e.strip()[:200])
    soft = bytearray(data)
    flags, = struct.unpack_from('<I', soft, 36)
    struct.pack_into('<I', soft, 36, (flags & ~0x400) | 0x200)
    (WORK / 'soft').write_bytes(bytes(soft))
    rc, o, e = pkg('check-elf', WORK / 'soft')
    check('soft-float ARM ELF rejected', rc == 2 and 'hard-float' in e, e)

    # Build / determinism
    out1, out2, out3 = WORK / 'out1', WORK / 'out2', WORK / 'out3'
    rc, o, e = pkg(*build_args(arm, out1))
    check('build ARM package', rc == 0, e)
    rc, o, e = pkg(*build_args(arm, out2))
    t1, t2 = out1 / 'hello-fixture-1.0.0.tar', out2 / 'hello-fixture-1.0.0.tar'
    check('rebuild byte-identical', rc == 0 and t1.read_bytes() == t2.read_bytes(), f'{sha(t1)} vs {sha(t2)}')
    rc, o, e = pkg('build', *build_args(host, WORK / 'outh')[1:])
    check('build refuses host binary', rc == 2 and 'ELFCLASS32' in e and not (WORK / 'outh').exists(), e)
    changed = WORK / 'hello-arm-changed'
    changed.write_bytes(data + b'\0')  # one appended byte: still valid ELF, different payload
    rc, o, e = pkg(*build_args(changed, out3))
    t3 = out3 / 'hello-fixture-1.0.0.tar'
    check('payload change changes identity', rc == 0 and sha(t3) != sha(t1), e)
    rc, o, e = pkg('verify', t1)
    check('verify accepts good package', rc == 0 and o.startswith('OK'), e)
    rc, o, e = pkg('inspect', t1)
    check('inspect prints manifest', rc == 0 and json.loads(o)['manifest']['entry'] == 'bin/hello-fixture', e)
    m = json.loads((out1 / 'hello-fixture-1.0.0.manifest.json').read_text(encoding='utf-8'))
    check('manifest has no host path leakage',
          str(ROOT) not in json.dumps(m) and '/mnt/' not in json.dumps(m) and set(m['files']) == {
              'bin/hello-fixture', 'source/hello-arm.c', 'licenses/LICENSE-fixture.txt'}, json.dumps(m))
    with tarfile.open(t1) as t:
        meta_ok = all(ti.mtime == 0 and ti.uid == 0 and ti.gid == 0 for ti in t)
    check('tar metadata normalized', meta_ok)

    # Bad input arguments
    rc, o, e = pkg('build', '--id', 'Bad_ID', '--name', 'x', '--version', '1', '--binary', arm, '--out-dir', WORK / 'x')
    check('invalid id rejected', rc == 2 and '--id' in e, e)
    rc, o, e = pkg('build', '--id', 'ok', '--name', 'x', '--version', '../1', '--binary', arm, '--out-dir', WORK / 'x')
    check('invalid version rejected', rc == 2 and '--version' in e, e)

    # Tampered archives
    def tampered(label, mutate, expect):
        dst = WORK / f'bad-{label}.tar'
        rewrite(t1, dst, mutate)
        rc, o, e = pkg('verify', dst)
        check(f'verify rejects {label}', rc != 0 and expect in e, e)

    def add(name, data=b'x', kind=tarfile.REGTYPE, mode=0o644, link=''):
        def f(items):
            ti = tarfile.TarInfo(name)
            ti.type, ti.mode, ti.linkname = kind, mode, link
            return items + [(ti, data)]
        return f

    def edit(suffix, fn):
        def f(items):
            return [(ti, fn(ti, d) if ti.name.endswith(suffix) else d) for ti, d in items]
        return f

    tampered('traversal', add('hello-fixture-1.0.0/../evil'), 'unsafe path')
    tampered('absolute', add('/etc/evil'), 'unsafe path')
    tampered('duplicate', lambda it: it + [next((ti, d) for ti, d in it if ti.name.endswith('bin/hello-fixture'))],
             'duplicate entry')
    tampered('symlink', add('hello-fixture-1.0.0/bin/link', kind=tarfile.SYMTYPE, link='/etc/passwd'),
             'unsupported member type')
    tampered('unlisted', add('hello-fixture-1.0.0/bin/extra'), 'unlisted payload')
    tampered('missing', lambda it: [(ti, d) for ti, d in it if not ti.name.endswith('source/hello-arm.c')],
             'missing payload')
    tampered('checksum', edit('source/hello-arm.c', lambda ti, d: d + b'//'), 'checksum/size mismatch')

    def chmod(suffix, mode):
        def f(items):
            for ti, _ in items:
                if ti.name.endswith(suffix):
                    ti.mode = mode
            return items
        return f
    tampered('setuid-mode', chmod('bin/hello-fixture', 0o4755), 'mode')
    tampered('nonexec-entry', chmod('bin/hello-fixture', 0o644), 'mode')

    def swap_host(ti, d):
        return host.read_bytes()

    def resum(items):
        # Swap binary and consistently rewrite manifest checksums: only ELF validation should catch it.
        hb = host.read_bytes()
        out = []
        for ti, d in items:
            if ti.name.endswith('bin/hello-fixture'):
                d = hb
            elif ti.name.endswith('manifest.json'):
                mm = json.loads(d)
                mm['files']['bin/hello-fixture'] = {'sha256': hashlib.sha256(hb).hexdigest(), 'size': len(hb)}
                d = (json.dumps(mm, indent=2, sort_keys=True) + '\n').encode()
            elif ti.name.endswith('SHA256SUMS'):
                mm_files = None
            out.append((ti, d))
        return out
    tampered('host-binary-with-consistent-checksums', resum, 'entry binary: ELF')

    def bad_manifest_path(ti, d):
        mm = json.loads(d)
        mm['files']['../x'] = {'sha256': '0' * 64, 'size': 0}
        return (json.dumps(mm) + '\n').encode()
    tampered('manifest-traversal-path', edit('manifest.json', bad_manifest_path), 'not of form')
    tampered('two-roots', add('other/file'), 'one top-level')

    # verify never extracts: nothing new appeared beside the package
    before = set(os.listdir(WORK))
    pkg('verify', WORK / 'bad-traversal.tar')
    check('verify does not extract', set(os.listdir(WORK)) == before and not (ROOT / 'local/app-packages/evil').exists())

    passed = sum(ok for _, ok in RESULTS)
    print(f'\n{passed}/{len(RESULTS)} passed')
    print('fixture ARM sha256', sha(arm))
    print('package sha256', sha(t1))
    return 0 if passed == len(RESULTS) else 1


if __name__ == '__main__':
    raise SystemExit(main())
