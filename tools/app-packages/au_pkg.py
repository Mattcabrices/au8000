#!/usr/bin/env python3
"""au-pkg: deterministic packages for static ARMv7 (ELF32 LE, EABI hard-float) CLI and Wayland GUI programs.

Commands:
  build   --id ID --name NAME --version VER --binary FILE [--description TEXT]
          [--source FILE ...] [--license FILE ...] [--license-id SPDX] [--compiler-command TEXT]
          --out-dir DIR
  inspect PACKAGE.tar
  verify  PACKAGE.tar
  check-elf FILE

Never extracts archives; inspect/verify read members in memory only.
ELF validation is a static structural check. It does NOT prove runtime compatibility.
Standard library only; UTF-8 explicit everywhere.
"""
import argparse
import hashlib
import io
import json
import re
import struct
import sys
import tarfile
from pathlib import Path, PurePosixPath

SCHEMA_VERSION = 1
ID_RE = re.compile(r'^[a-z0-9](?:[a-z0-9-]{0,38}[a-z0-9])?$')
VERSION_RE = re.compile(r'^[0-9A-Za-z][0-9A-Za-z.+~-]{0,31}$')
FILE_RE = re.compile(r'^[A-Za-z0-9._+-]{1,64}$')
MAX_NAME = 64
MAX_DESC = 512
MAX_CMD = 1024
MAX_BINARY = 64 * 1024 * 1024
MAX_EXTRA = 4 * 1024 * 1024
MAX_FILES = 64
MAX_MANIFEST = 256 * 1024
MAX_MEMBERS = 256
FIXED_MTIME = 0
DIRS = ('bin', 'licenses', 'source')

# ELF constants
PT_LOAD, PT_DYNAMIC, PT_INTERP = 1, 2, 3
ET_EXEC, ET_DYN = 2, 3
EM_ARM = 40
EF_ARM_EABIMASK = 0xFF000000
EF_ARM_ABI_FLOAT_HARD = 0x400
EF_ARM_ABI_FLOAT_SOFT = 0x200
DT_NULL, DT_NEEDED = 0, 1


class PkgError(Exception):
    pass


def check_elf(data):
    """Return a dict describing a validated static ARM ELF; raise PkgError otherwise."""
    n = len(data)
    if n < 52:
        raise PkgError(f'ELF: file too short ({n} bytes) for an ELF32 header; truncated or not ELF')
    if data[:4] != b'\x7fELF':
        raise PkgError('ELF: bad magic; not an ELF executable')
    if data[4] != 1:
        raise PkgError(f'ELF: class {data[4]} is not ELFCLASS32; this is likely a 64-bit/host binary. '
                       'Rebuild with zig cc -target arm-linux-musleabihf -static')
    if data[5] != 1:
        raise PkgError('ELF: not little-endian; ARMv7 target requires little-endian')
    if data[6] != 1:
        raise PkgError(f'ELF: unsupported ident version {data[6]}')
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags, e_ehsize,
     e_phentsize, e_phnum, e_shentsize, e_shnum, _shstrndx) = struct.unpack_from('<HHIIIIIHHHHHH', data, 16)
    if e_machine != EM_ARM:
        raise PkgError(f'ELF: e_machine={e_machine}, expected 40 (ARM). Wrong architecture; '
                       'rebuild with -target arm-linux-musleabihf')
    if e_version != 1:
        raise PkgError(f'ELF: e_version={e_version}, expected 1')
    abi_ver = (e_flags & EF_ARM_EABIMASK) >> 24
    if abi_ver != 5:
        raise PkgError(f'ELF: ARM EABI version {abi_ver} (flags 0x{e_flags:08x}); only EABI5 accepted')
    if e_flags & EF_ARM_ABI_FLOAT_SOFT or not e_flags & EF_ARM_ABI_FLOAT_HARD:
        raise PkgError(f'ELF: flags 0x{e_flags:08x} do not declare hard-float ABI; expected eabihf')
    if e_type == ET_DYN:
        linkage_note = 'ET_DYN'
    elif e_type == ET_EXEC:
        linkage_note = 'ET_EXEC'
    else:
        raise PkgError(f'ELF: e_type={e_type} is not an executable (ET_EXEC=2)')
    if e_ehsize != 52 or e_phentsize != 32:
        raise PkgError(f'ELF: unexpected header sizes ehsize={e_ehsize} phentsize={e_phentsize}')
    if not 1 <= e_phnum <= 64:
        raise PkgError(f'ELF: program header count {e_phnum} outside 1..64')
    if e_phoff < 52 or e_phoff + e_phnum * 32 > n:
        raise PkgError(f'ELF: program headers (off {e_phoff}, {e_phnum} entries) exceed file size {n}; truncated')
    if e_shoff and (e_shentsize != 40 or e_shoff + e_shnum * 40 > n):
        raise PkgError(f'ELF: section header table (off {e_shoff}, {e_shnum} entries) exceeds file size {n}; '
                       'truncated or corrupt')
    loads = []
    dynamic = None
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, _paddr, p_filesz, p_memsz, p_flags, _align = struct.unpack_from(
            '<IIIIIIII', data, e_phoff + 32 * i)
        if p_type == PT_INTERP:
            end = data.find(b'\0', p_offset, min(n, p_offset + 256)) if p_offset < n else -1
            interp = data[p_offset:end].decode('ascii', 'replace') if end > 0 else '?'
            raise PkgError(f'ELF: PT_INTERP requests dynamic loader {interp!r}; dynamic binaries are '
                           'unsupported by the managed launcher path. Link with -static')
        if p_type in (PT_LOAD, PT_DYNAMIC):
            if p_offset + p_filesz > n:
                raise PkgError(f'ELF: segment {i} (off {p_offset} size {p_filesz}) exceeds file size {n}; truncated')
            if p_filesz > p_memsz and p_type == PT_LOAD:
                raise PkgError(f'ELF: segment {i} filesz > memsz')
            if p_vaddr + p_memsz > 0xFFFFFFFF:
                raise PkgError(f'ELF: segment {i} address range overflows 32 bits')
        if p_type == PT_LOAD:
            loads.append((p_vaddr, p_memsz, p_flags))
        elif p_type == PT_DYNAMIC:
            dynamic = (p_offset, p_filesz)
    if not loads:
        raise PkgError('ELF: no PT_LOAD segments')
    if not any(v <= e_entry < v + m and f & 1 for v, m, f in loads):
        raise PkgError(f'ELF: entry 0x{e_entry:x} is not inside an executable PT_LOAD segment')
    if dynamic:
        off, size = dynamic
        for j in range(min(size // 8, 4096)):
            tag, _val = struct.unpack_from('<iI', data, off + 8 * j)
            if tag == DT_NULL:
                break
            if tag == DT_NEEDED:
                raise PkgError('ELF: DT_NEEDED shared-library dependency present; '
                               'dynamic binaries are unsupported. Link with -static')
    if e_type == ET_DYN:
        raise PkgError('ELF: static-PIE (ET_DYN without interpreter) is a format the existing '
                       'adapter has not established; rebuild as static ET_EXEC (-static, no -static-pie)')
    return {'machine': 'ARM', 'class': 32, 'endian': 'little', 'abi': 'eabihf', 'linkage': 'static',
            'elf_type': linkage_note, 'entry': f'0x{e_entry:08x}', 'eabi_version': abi_ver,
            'load_segments': len(loads)}


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def read_bounded(path, limit, what):
    p = Path(path)
    if not p.is_file():
        raise PkgError(f'{what}: {path} is not a regular file')
    size = p.stat().st_size
    if size > limit:
        raise PkgError(f'{what}: {path} is {size} bytes, limit {limit}')
    return p.read_bytes()


def safe_basename(path, what):
    base = Path(path).name
    if not FILE_RE.match(base) or base in ('.', '..'):
        raise PkgError(f'{what}: file name {base!r} must match {FILE_RE.pattern}')
    return base


def validate_text(value, limit, what, allow_newline=False):
    if not isinstance(value, str) or len(value) > limit:
        raise PkgError(f'{what}: must be a string of at most {limit} characters')
    for ch in value:
        if ord(ch) < 32 and not (allow_newline and ch == '\n'):
            raise PkgError(f'{what}: control characters are not allowed')
    return value


def tar_info(name, size, mode, kind=tarfile.REGTYPE):
    ti = tarfile.TarInfo(name)
    ti.size = size if kind == tarfile.REGTYPE else 0
    ti.mode = mode
    ti.type = kind
    ti.mtime = FIXED_MTIME
    ti.uid = ti.gid = 0
    ti.uname = ti.gname = 'root'
    return ti


def expected_mode(path, entry):
    return 0o755 if path == entry else 0o644


def build(args):
    if not ID_RE.match(args.id):
        raise PkgError(f'--id {args.id!r} must match {ID_RE.pattern} (lowercase letters/digits/hyphen, max 40)')
    if not VERSION_RE.match(args.version):
        raise PkgError(f'--version {args.version!r} must match {VERSION_RE.pattern}')
    validate_text(args.name, MAX_NAME, '--name')
    if not args.name.strip():
        raise PkgError('--name must not be empty')
    validate_text(args.description, MAX_DESC, '--description')
    if args.compiler_command:
        validate_text(args.compiler_command, MAX_CMD, '--compiler-command')
    if args.license_id and not re.match(r'^[A-Za-z0-9.+ ()-]{1,64}$', args.license_id):
        raise PkgError('--license-id must be an SPDX-like expression')
    binary = read_bounded(args.binary, MAX_BINARY, '--binary')
    elf = check_elf(binary)
    entry = f'bin/{args.id}'
    payload = {entry: binary}
    prov_sources, prov_licenses = [], []
    for opt, directory, dest in (('--source', 'source', prov_sources), ('--license', 'licenses', prov_licenses)):
        for f in getattr(args, directory if directory == 'source' else 'license') or []:
            rel = f'{directory}/{safe_basename(f, opt)}'
            if rel in payload:
                raise PkgError(f'{opt}: duplicate package path {rel}')
            payload[rel] = read_bounded(f, MAX_EXTRA, opt)
            dest.append(rel)
    if len(payload) > MAX_FILES:
        raise PkgError(f'too many files ({len(payload)} > {MAX_FILES})')
    files = {p: {'sha256': sha256(b), 'size': len(b)} for p, b in sorted(payload.items())}
    manifest = {
        'schema_version': SCHEMA_VERSION,
        'id': args.id, 'name': args.name, 'version': args.version, 'description': args.description,
        'kind': getattr(args, 'kind', 'cli'), 'entry': entry,
        'target': {k: elf[k] for k in ('machine', 'class', 'endian', 'abi', 'linkage')},
        'elf': {'type': elf['elf_type'], 'entry': elf['entry'], 'eabi_version': elf['eabi_version']},
        'files': files,
        'provenance': {
            'sources': {p: files[p]['sha256'] for p in prov_sources},
            'licenses': prov_licenses,
            'license_id': args.license_id or None,
            'compiler_command': args.compiler_command or None,
            'notes': None if prov_licenses else 'no licence file supplied; none bundled',
        },
    }
    mbytes = (json.dumps(manifest, indent=2, sort_keys=True, ensure_ascii=True) + '\n').encode('utf-8')
    sums = ''.join(f'{files[p]["sha256"]}  {p}\n' for p in files).encode('utf-8')
    root = f'{args.id}-{args.version}'
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w', format=tarfile.USTAR_FORMAT) as tar:
        tar.addfile(tar_info(f'{root}/', 0, 0o755, tarfile.DIRTYPE))
        tar.addfile(tar_info(f'{root}/manifest.json', len(mbytes), 0o644), io.BytesIO(mbytes))
        tar.addfile(tar_info(f'{root}/SHA256SUMS', len(sums), 0o644), io.BytesIO(sums))
        present = sorted({p.split('/')[0] for p in payload})
        for d in present:
            tar.addfile(tar_info(f'{root}/{d}/', 0, 0o755, tarfile.DIRTYPE))
            for p in sorted(x for x in payload if x.startswith(d + '/')):
                tar.addfile(tar_info(f'{root}/{p}', len(payload[p]), expected_mode(p, entry)),
                            io.BytesIO(payload[p]))
    data = buf.getvalue()
    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    tar_path = out / f'{root}.tar'
    tmp = tar_path.with_suffix('.tar.tmp')
    tmp.write_bytes(data)
    tmp.replace(tar_path)
    (out / f'{root}.manifest.json').write_bytes(mbytes)
    digest = sha256(data)
    (out / f'{root}.tar.sha256').write_text(f'{digest}  {tar_path.name}\n', encoding='utf-8', newline='\n')
    print(f'built {tar_path} sha256={digest} binary_sha256={files[entry]["sha256"]}')
    return 0


def read_package(path):
    """Read and fully validate a package; return (manifest, members dict, root). Raises PkgError."""
    p = Path(path)
    if not p.is_file() or p.stat().st_size > MAX_BINARY + 16 * MAX_EXTRA:
        raise PkgError(f'{path}: missing or too large')
    problems = []
    members = {}
    dirs = set()
    try:
        tar = tarfile.open(p, mode='r:')
    except tarfile.TarError as e:
        raise PkgError(f'{path}: not a readable uncompressed tar ({e})')
    with tar:
        infos = []
        for ti in tar:
            infos.append(ti)
            if len(infos) > MAX_MEMBERS:
                raise PkgError(f'too many archive members (> {MAX_MEMBERS})')
        roots = set()
        for ti in infos:
            name = ti.name.rstrip('/')
            pp = PurePosixPath(name)
            if (ti.name.startswith('/') or '\\' in ti.name or any(c in ('..', '.', '') for c in pp.parts)
                    or len(ti.name) > 200):
                problems.append(f'unsafe path {ti.name!r}')
                continue
            roots.add(pp.parts[0])
            if ti.isdir():
                if ti.mode & 0o7777 != 0o755:
                    problems.append(f'{ti.name}: directory mode {oct(ti.mode)} != 0o755')
                dirs.add(name)
                continue
            if not ti.isreg():
                problems.append(f'{ti.name}: unsupported member type {ti.type!r} (only regular files/dirs)')
                continue
            if ti.uid or ti.gid:
                problems.append(f'{ti.name}: owner {ti.uid}:{ti.gid} != 0:0')
            if name in members:
                problems.append(f'duplicate entry {name!r}')
                continue
            if ti.size > MAX_BINARY:
                problems.append(f'{ti.name}: too large')
                continue
            members[name] = (ti.mode & 0o7777, tar.extractfile(ti).read())
    if len(roots) != 1:
        raise PkgError('; '.join(problems + [f'expected exactly one top-level directory, found {sorted(roots)}']))
    root = roots.pop()
    mkey = f'{root}/manifest.json'
    if mkey not in members:
        raise PkgError('; '.join(problems + ['manifest.json missing']))
    raw = members[mkey][1]
    if len(raw) > MAX_MANIFEST:
        raise PkgError('manifest too large')
    try:
        manifest = json.loads(raw.decode('utf-8'))
    except (UnicodeDecodeError, json.JSONDecodeError) as e:
        raise PkgError(f'manifest.json is not valid UTF-8 JSON: {e}')
    return manifest, members, dirs, root, problems


def verify_manifest(manifest, members, dirs, root, problems):
    m = manifest
    if not isinstance(m, dict) or m.get('schema_version') != SCHEMA_VERSION:
        problems.append(f'schema_version must be {SCHEMA_VERSION}')
        return problems
    pid, ver = m.get('id'), m.get('version')
    if not isinstance(pid, str) or not ID_RE.match(pid):
        problems.append(f'invalid id {pid!r}')
    if not isinstance(ver, str) or not VERSION_RE.match(ver):
        problems.append(f'invalid version {ver!r}')
    if root != f'{pid}-{ver}':
        problems.append(f'top-level directory {root!r} != "<id>-<version>"')
    for key, lim in (('name', MAX_NAME), ('description', MAX_DESC)):
        try:
            validate_text(m.get(key), lim, key)
        except PkgError as e:
            problems.append(str(e))
    if m.get('kind') not in ('cli', 'gui'):
        problems.append(f'kind {m.get("kind")!r} unsupported (expected "cli" or "gui")')
    entry = m.get('entry')
    if entry != f'bin/{pid}':
        problems.append(f'entry {entry!r} != "bin/<id>"')
    want_target = {'machine': 'ARM', 'class': 32, 'endian': 'little', 'abi': 'eabihf', 'linkage': 'static'}
    if m.get('target') != want_target:
        problems.append(f'target {m.get("target")!r} != {want_target}')
    files = m.get('files')
    if not isinstance(files, dict) or not files or len(files) > MAX_FILES:
        problems.append('files must be a non-empty object')
        return problems
    for rel, meta in files.items():
        pp = PurePosixPath(rel) if isinstance(rel, str) else None
        if (pp is None or rel.startswith('/') or len(pp.parts) != 2 or pp.parts[0] not in DIRS
                or not FILE_RE.match(pp.parts[1]) or pp.parts[1] in ('.', '..')):
            problems.append(f'manifest path {rel!r} not of form <bin|licenses|source>/<name>')
            continue
        key = f'{root}/{rel}'
        if key not in members:
            problems.append(f'missing payload {rel}')
            continue
        mode, data = members[key]
        if not isinstance(meta, dict) or meta.get('size') != len(data) or meta.get('sha256') != sha256(data):
            problems.append(f'checksum/size mismatch for {rel}')
        if mode != expected_mode(rel, entry):
            problems.append(f'{rel}: mode {oct(mode)} != {oct(expected_mode(rel, entry))}')
    allowed = {f'{root}/manifest.json', f'{root}/SHA256SUMS'} | {f'{root}/{r}' for r in files}
    for name in members:
        if name not in allowed:
            problems.append(f'unlisted payload {name[len(root) + 1:]}')
    for d in dirs:
        if d != root and not (d.startswith(root + '/') and d[len(root) + 1:] in DIRS):
            problems.append(f'unexpected directory {d}')
    sums_key = f'{root}/SHA256SUMS'
    if sums_key in members and isinstance(files, dict):
        want = ''.join(f'{files[p]["sha256"]}  {p}\n' for p in sorted(files)
                       if isinstance(files[p], dict) and 'sha256' in files[p]).encode()
        if members[sums_key][1] != want:
            problems.append('SHA256SUMS does not match manifest files')
    else:
        problems.append('SHA256SUMS missing')
    ekey = f'{root}/{entry}'
    if ekey in members:
        try:
            elf = check_elf(members[ekey][1])
            if m.get('elf', {}).get('type') != elf['elf_type']:
                problems.append('manifest elf.type disagrees with binary')
        except PkgError as e:
            problems.append(f'entry binary: {e}')
    prov = m.get('provenance', {})
    for rel in list(prov.get('sources', {})) + list(prov.get('licenses', [])):
        if rel not in files:
            problems.append(f'provenance references unlisted file {rel}')
    return problems


def cmd_verify(args):
    manifest, members, dirs, root, problems = read_package(args.package)
    problems = verify_manifest(manifest, members, dirs, root, problems)
    if problems:
        for pr in problems:
            print(f'FAIL: {pr}', file=sys.stderr)
        return 1
    data = Path(args.package).read_bytes()
    print(f'OK {args.package} id={manifest["id"]} version={manifest["version"]} sha256={sha256(data)}')
    return 0


def cmd_inspect(args):
    manifest, members, dirs, root, problems = read_package(args.package)
    print(json.dumps({'root': root, 'manifest': manifest,
                      'members': {k: {'mode': oct(v[0]), 'size': len(v[1])} for k, v in sorted(members.items())},
                      'archive_sha256': sha256(Path(args.package).read_bytes())}, indent=2, sort_keys=True))
    if problems:
        print('structural problems: ' + '; '.join(problems), file=sys.stderr)
    return 0


def cmd_check_elf(args):
    print(json.dumps(check_elf(read_bounded(args.file, MAX_BINARY, 'file')), sort_keys=True))
    return 0


def main(argv=None):
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding='utf-8', errors='replace')
        except AttributeError:
            pass
    ap = argparse.ArgumentParser(prog='au-pkg', description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    b = sub.add_parser('build')
    b.add_argument('--id', required=True)
    b.add_argument('--name', required=True)
    b.add_argument('--version', required=True)
    b.add_argument('--binary', required=True)
    b.add_argument('--kind', choices=('cli', 'gui'), default='cli',
                   help='GUI programs use the existing Wayland compositor')
    b.add_argument('--description', default='')
    b.add_argument('--source', action='append')
    b.add_argument('--license', action='append')
    b.add_argument('--license-id')
    b.add_argument('--compiler-command')
    b.add_argument('--out-dir', required=True)
    b.set_defaults(func=build)
    for name, fn in (('inspect', cmd_inspect), ('verify', cmd_verify)):
        s = sub.add_parser(name)
        s.add_argument('package')
        s.set_defaults(func=fn)
    c = sub.add_parser('check-elf')
    c.add_argument('file')
    c.set_defaults(func=cmd_check_elf)
    args = ap.parse_args(argv)
    try:
        return args.func(args)
    except PkgError as e:
        print(f'au-pkg: error: {e}', file=sys.stderr)
        return 2


if __name__ == '__main__':
    raise SystemExit(main())
