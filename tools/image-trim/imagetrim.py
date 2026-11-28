#!/usr/bin/env python3
"""Trim an ARM Linux package rootfs tar to the dependency closure of explicit seeds.

Reads the input tar without extracting it. Every path is resolved inside a
virtual root built from the archive entries: absolute symlinks restart at the
archive root, '..' is clamped at the root, and nothing on the host filesystem
is ever consulted. ELF32 little-endian ARM objects are parsed for PT_INTERP and
PT_DYNAMIC (DT_NEEDED, DT_SONAME, DT_RPATH, DT_RUNPATH); the dynamic string
table is located through the PT_LOAD virtual-address mapping with bounds
checks. Libraries are resolved like musl's loader: the requesting object's
RPATH/RUNPATH chain, then the system path (etc/ld-musl-<arch>.path if present,
else /lib:/usr/local/lib:/usr/lib). Programs in the archive are never executed.

Usage (defaults reproduce the AU8000 headless Weston/pixman/kiosk closure):
  python tools/image-trim/imagetrim.py [--input TAR] [--package-db FILE]
      [--process-log LOG] [--seed PATH]... [--no-default-seeds]
      [--search-path DIRS] [--extra PATH]... [--output TAR] [--manifest JSON]
      [--mtime N] [--no-compress-estimate]

Exit: 0 closure complete and archive written; 1 unresolved/invalid required
dependency (manifest written, archive not); 2 invalid input archive; 3 usage.
"""
import argparse
import gzip
import hashlib
import io
import json
import os
import re
import struct
import sys
import tarfile
from collections import OrderedDict

TOOL_VERSION = "1.0"
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DEFAULT_SEEDS = [
    "/usr/bin/weston",
    "/usr/lib/libweston-14/headless-backend.so",
    "/usr/lib/weston/kiosk-shell.so",
]
MUSL_DEFAULT_PATH = ["/lib", "/usr/local/lib", "/usr/lib"]
DEFAULT_MTIME = 1767225600  # 2026-01-01T00:00:00Z, same epoch as the primary image builder
MAX_SYMLINK_HOPS = 40
# Retained only if the closure proves they are needed; reported if retained.
BULK_PATTERNS = [
    ("mesa/gallium", r"(^|/)(libgallium|libGL|libEGL|libGLES|libgbm|libglapi|dri/|gallium-pipe/)"),
    ("llvm", r"(^|/)libLLVM"),
    ("spirv", r"(^|/)libSPIRV"),
    ("vulkan", r"(^|/)libvulkan"),
    ("gstreamer", r"(^|/)(libgst|gstreamer-1\.0/)"),
    ("pipewire/spa", r"(^|/)(libpipewire|pipewire-0\.3/|spa-0\.2/)"),
    ("libcamera", r"(^|/)libcamera"),
    ("x11/xcb", r"(^|/)(libX11|libX[a-z]|libxcb)"),
]
LICENCE_RE = re.compile(r"(^|/)(licen[cs]es?(/|$)|[^/]*(licen[cs]e|copying|copyright|notice)[^/]*$)", re.I)
# Non-ELF data a retained library *may* read; listed for review, retained only via --extra.
DATA_CANDIDATES = [
    ("libxkbcommon.so", "usr/share/X11/xkb",
     "keymap data; compiled only when a seat gains a keyboard. The tested headless run reported keyboard=no."),
    ("libfontconfig.so", "etc/fonts", "fontconfig configuration; only read if fontconfig is initialised."),
    ("libgio-2.0.so", "usr/lib/gio/modules", "GIO extension modules; only loaded on demand."),
    ("libinput.so", "usr/share/libinput", "device quirks; only read by libinput-based backends."),
]
DEFAULT_EXTRAS = ["tmp", "run", "proc", "sys", "dev", "var/tmp", "dev/null", "dev/zero", "dev/random",
                  "dev/urandom", "dev/console"]


class TrimError(Exception):
    pass


class InputError(Exception):
    pass


# ----------------------------------------------------------------------- ELF

class ElfError(Exception):
    pass


PT_LOAD, PT_DYNAMIC, PT_INTERP = 1, 2, 3
DT_NULL, DT_NEEDED, DT_STRTAB, DT_STRSZ, DT_SONAME, DT_RPATH, DT_RUNPATH = 0, 1, 5, 10, 14, 15, 29
EM_ARM = 40


def is_elf(data):
    return data[:4] == b"\x7fELF"


def parse_elf(data):
    """Return dict(type, interp, needed, soname, rpath, runpath) for ELF32 LE ARM; raise ElfError."""
    if len(data) < 52 or not is_elf(data):
        raise ElfError("not an ELF file or truncated header")
    if data[4] != 1 or data[5] != 1:
        raise ElfError(f"unsupported ELF class/data {data[4]}/{data[5]} (need ELF32 little-endian)")
    (e_type, e_machine, _ver, _entry, e_phoff, _shoff, _flags, _ehsize, e_phentsize, e_phnum) = \
        struct.unpack_from("<HHIIIIIHHH", data, 16)
    if e_machine != EM_ARM:
        raise ElfError(f"e_machine {e_machine} is not ARM ({EM_ARM})")
    if e_phnum and e_phentsize != 32:
        raise ElfError(f"unexpected e_phentsize {e_phentsize}")
    if e_phoff + e_phnum * 32 > len(data) or e_phoff + e_phnum * 32 < e_phoff:
        raise ElfError("program headers extend past end of file")
    phdrs = []
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, _paddr, p_filesz, p_memsz, _pflags, _align = \
            struct.unpack_from("<IIIIIIII", data, e_phoff + i * 32)
        phdrs.append((p_type, p_offset, p_vaddr, p_filesz, p_memsz))
    info = {"type": {2: "exec", 3: "dyn"}.get(e_type, f"type{e_type}"), "interp": None,
            "needed": [], "soname": None, "rpath": [], "runpath": []}
    for p_type, off, _va, fsz, _msz in phdrs:
        if p_type == PT_INTERP:
            if off + fsz > len(data) or fsz == 0:
                raise ElfError("PT_INTERP out of bounds")
            raw = data[off:off + fsz]
            if b"\0" not in raw:
                raise ElfError("PT_INTERP not NUL-terminated")
            info["interp"] = raw.split(b"\0", 1)[0].decode("utf-8", "strict")
    dyn = [p for p in phdrs if p[0] == PT_DYNAMIC]
    if not dyn:
        return info
    if len(dyn) > 1:
        raise ElfError("multiple PT_DYNAMIC segments")
    _t, doff, _dva, dsz, _dmsz = dyn[0]
    if doff + dsz > len(data):
        raise ElfError("PT_DYNAMIC out of bounds")
    entries = []
    for pos in range(doff, doff + dsz - dsz % 8, 8):
        tag, val = struct.unpack_from("<iI", data, pos)
        if tag == DT_NULL:
            break
        entries.append((tag, val))
    else:
        if dsz:
            raise ElfError("PT_DYNAMIC has no DT_NULL terminator")
    tags = {}
    for tag, val in entries:
        tags.setdefault(tag, []).append(val)
    if DT_STRTAB not in tags or DT_STRSZ not in tags:
        if any(t in tags for t in (DT_NEEDED, DT_SONAME, DT_RPATH, DT_RUNPATH)):
            raise ElfError("dynamic strings referenced without DT_STRTAB/DT_STRSZ")
        return info
    strtab_va, strsz = tags[DT_STRTAB][0], tags[DT_STRSZ][0]
    stroff = None
    for p_type, off, va, fsz, _msz in phdrs:
        if p_type == PT_LOAD and va <= strtab_va and strtab_va + strsz <= va + fsz:
            stroff = off + (strtab_va - va)
            break
    if stroff is None:
        raise ElfError(f"DT_STRTAB 0x{strtab_va:x}+{strsz} not inside any PT_LOAD file image")
    if stroff + strsz > len(data):
        raise ElfError("dynamic string table extends past end of file")
    strtab = data[stroff:stroff + strsz]

    def string(o):
        if o >= strsz:
            raise ElfError(f"dynamic string offset {o} outside DT_STRSZ {strsz}")
        end = strtab.find(b"\0", o)
        if end < 0:
            raise ElfError(f"dynamic string at {o} not NUL-terminated within DT_STRSZ")
        return strtab[o:end].decode("utf-8", "strict")

    info["needed"] = [string(v) for v in tags.get(DT_NEEDED, [])]
    if DT_SONAME in tags:
        info["soname"] = string(tags[DT_SONAME][0])
    for tag, key in ((DT_RPATH, "rpath"), (DT_RUNPATH, "runpath")):
        for v in tags.get(tag, []):
            info[key].extend(x for x in string(v).split(":") if x)
    return info


# ------------------------------------------------------------------- archive

def norm_name(name):
    if "\0" in name:
        raise InputError(f"NUL in archive path {name!r}")
    if name.startswith("/"):
        raise InputError(f"absolute archive path {name!r}")
    parts = [p for p in name.split("/") if p not in ("", ".")]
    if any(p == ".." for p in parts):
        raise InputError(f"'..' in archive path {name!r}")
    return "/".join(parts)


class Archive:
    """Read-only view of a tar archive as a virtual root filesystem."""

    def __init__(self, path):
        self.path = path
        self.tar = tarfile.open(path, "r:")
        self.entries = OrderedDict()
        self._data = {}
        for m in self.tar.getmembers():
            name = norm_name(m.name)
            if name == "":
                if not m.isdir():
                    raise InputError("archive root entry is not a directory")
                continue
            if name in self.entries:
                raise InputError(f"duplicate archive entry {name}")
            if m.islnk():
                raise InputError(f"hardlink entries are not supported: {name} -> {m.linkname}")
            if not (m.isdir() or m.isreg() or m.issym() or m.ischr() or m.isblk() or m.isfifo()):
                raise InputError(f"unsupported entry type {m.type!r}: {name}")
            if m.issym() and ("\0" in m.linkname or m.linkname == ""):
                raise InputError(f"invalid symlink target for {name}")
            self.entries[name] = m
        self.implicit_dirs = set()
        for name in self.entries:
            parts = name.split("/")
            for i in range(1, len(parts)):
                d = "/".join(parts[:i])
                if d not in self.entries:
                    self.implicit_dirs.add(d)
                elif not self.entries[d].isdir() and not self.entries[d].issym():
                    raise InputError(f"{name} is below non-directory {d}")

    def data(self, name):
        if name not in self._data:
            m = self.entries[name]
            if not m.isreg():
                raise TrimError(f"{name} is not a regular file")
            self._data[name] = self.tar.extractfile(m).read()
        return self._data[name]

    def kind(self, name):
        if name in self.implicit_dirs:
            return "dir"
        m = self.entries.get(name)
        if m is None:
            return None
        return "dir" if m.isdir() else "file" if m.isreg() else "symlink" if m.issym() else \
            "chr" if m.ischr() else "blk" if m.isblk() else "fifo"

    def resolve(self, path, follow_last=True):
        """Resolve an absolute or root-relative path inside the archive.

        Returns (final_name, traversed_symlinks). Raises TrimError on a missing
        component, a symlink loop or a file used as a directory.
        """
        queue = [p for p in path.split("/") if p not in ("", ".")]
        cur, used, hops = [], [], 0
        while queue:
            comp = queue.pop(0)
            if comp == "..":
                if cur:
                    cur.pop()
                continue
            cand = "/".join(cur + [comp])
            k = self.kind(cand)
            if k is None:
                raise TrimError(f"missing: /{cand} (while resolving {path})")
            last = not queue
            if k == "symlink" and (follow_last or not last):
                hops += 1
                if hops > MAX_SYMLINK_HOPS:
                    raise TrimError(f"symlink loop or more than {MAX_SYMLINK_HOPS} hops resolving {path}")
                used.append(cand)
                target = self.entries[cand].linkname
                if target.startswith("/"):
                    cur = []  # absolute targets restart at the archive root, never the host
                queue = [p for p in target.split("/") if p not in ("", ".")] + queue
                continue
            if not last and k != "dir":
                raise TrimError(f"not a directory: /{cand} (while resolving {path})")
            cur.append(comp)
        return "/".join(cur), used


# --------------------------------------------------------------- package db

def parse_package_db(text):
    """apk 'installed' format: blank-line separated records; F: dir, R: file."""
    packages, owner = [], {}
    for block in text.split("\n\n"):
        rec, cur_dir, files = {}, "", []
        for line in block.splitlines():
            if len(line) < 2 or line[1] != ":":
                continue
            k, v = line[0], line[2:]
            if k == "F":
                cur_dir = v
                files.append(v)
            elif k == "R":
                files.append(f"{cur_dir}/{v}" if cur_dir else v)
            elif k in "PVLoctAU":
                rec.setdefault(k, v)
        if "P" not in rec:
            continue
        pkg = {"name": rec["P"], "version": rec.get("V"), "license": rec.get("L"), "origin": rec.get("o"),
               "commit": rec.get("c"), "arch": rec.get("A"), "url": rec.get("U")}
        packages.append(pkg)
        for f in files:
            owner.setdefault(f, []).append(pkg["name"])
    return packages, owner


# ------------------------------------------------------------------- closure

class Closure:
    def __init__(self, ar, seeds, search_path, extras):
        self.ar = ar
        self.seeds = seeds
        self.search_path = search_path
        self.keep = OrderedDict()      # name -> {"reasons": [...], "class": proven|conservative}
        self.elf = {}                  # name -> parsed info
        self.needed_edges = []         # (requester, needed name, resolved)
        self.errors, self.warnings, self.missing, self.ambiguous = [], [], [], []
        self.interpreters = {}
        self.parent = {}               # name -> requester (first path from a seed)
        self.extras = extras

    def mark(self, name, reason, cls="proven"):
        e = self.keep.setdefault(name, {"reasons": [], "class": cls})
        if reason not in e["reasons"]:
            e["reasons"].append(reason)
        if cls == "proven":
            e["class"] = "proven"

    def keep_path(self, path, reason, cls="proven", follow_last=True):
        final, used = self.ar.resolve(path, follow_last=follow_last)
        for link in used:
            self.mark(link, f"symlink traversed for {path} ({reason})", cls)
        if final:
            self.mark(final, reason, cls)
        return final

    def lib_dirs(self, requester):
        """musl order: RPATH/RUNPATH of the requester and its loaders, then system path."""
        dirs, node, seen = [], requester, set()
        while node and node not in seen:
            seen.add(node)
            info = self.elf.get(node, {})
            origin = "/" + node.rsplit("/", 1)[0] if "/" in node else "/"
            for d in info.get("rpath", []) + info.get("runpath", []):
                if "$" in d.replace("$ORIGIN", "").replace("${ORIGIN}", ""):
                    self.warnings.append(f"{node}: unsupported dynamic token in search path {d!r}")
                    continue
                dirs.append(d.replace("${ORIGIN}", origin).replace("$ORIGIN", origin))
            node = self.parent.get(node)
        return dirs + self.search_path

    def find_library(self, needed, requester):
        if "/" in needed:
            try:
                return self.ar.resolve(needed)[0], needed
            except TrimError as e:
                if not str(e).startswith("missing:"):
                    self.errors.append(f"/{requester}: {needed}: {e}")
                return None, None
        hits = []
        for d in self.lib_dirs(requester):
            cand = f"{d.rstrip('/')}/{needed}"
            try:
                final, _ = self.ar.resolve(cand)
            except TrimError as e:
                if not str(e).startswith("missing:"):
                    # A loop or a file used as a directory is broken packaging, not absence.
                    self.errors.append(f"/{requester}: {needed} via {cand}: {e}")
                continue
            if self.ar.kind(final) == "file":
                hits.append((cand, final))
        if not hits:
            return None, None
        distinct = OrderedDict((f, c) for c, f in hits)
        if len(distinct) > 1:
            self.ambiguous.append({"needed": needed, "requester": requester, "chosen": hits[0][0],
                                   "shadowed": [c for c, f in hits[1:] if f != hits[0][1]]})
        return hits[0][1], hits[0][0]

    def add_object(self, name, queue):
        data = self.ar.data(name)
        if data[:2] == b"#!":
            interp = data[2:data.find(b"\n") if b"\n" in data else len(data)].strip().split()[0].decode()
            try:
                final = self.keep_path(interp, f"script interpreter of /{name}")
                queue.append(final)
                self.parent.setdefault(final, name)
            except TrimError as e:
                self.errors.append(f"/{name}: {e}")
            return
        if not is_elf(data):
            return
        try:
            info = parse_elf(data)
        except ElfError as e:
            self.errors.append(f"/{name}: invalid ELF: {e}")
            return
        self.elf[name] = info
        if info["interp"]:
            self.interpreters.setdefault(info["interp"], []).append(name)
            try:
                final = self.keep_path(info["interp"], f"PT_INTERP of /{name}")
                queue.append(final)
                self.parent.setdefault(final, name)
            except TrimError as e:
                self.errors.append(f"/{name}: interpreter {e}")
        for needed in info["needed"]:
            final, via = self.find_library(needed, name)
            if final is None:
                self.missing.append({"needed": needed, "requester": "/" + name,
                                     "searched": self.lib_dirs(name)})
                self.needed_edges.append(("/" + name, needed, None))
                continue
            self.keep_path(via, f"DT_NEEDED {needed} of /{name}")
            self.needed_edges.append(("/" + name, needed, "/" + final))
            if final not in self.elf and final not in queue:
                self.parent.setdefault(final, name)
                queue.append(final)

    def run(self):
        queue = []
        for s in self.seeds:
            try:
                final = self.keep_path(s, "explicit seed")
            except TrimError as e:
                self.errors.append(f"seed {s}: {e}")
                continue
            if self.ar.kind(final) != "file":
                self.errors.append(f"seed {s} resolves to /{final}, not a regular file")
                continue
            queue.append(final)
        done = set()
        while queue:
            name = queue.pop(0)
            if name in done:
                continue
            done.add(name)
            self.add_object(name, queue)
        for name in self.elf:
            soname = self.elf[name]["soname"]
            for req, needed, final in self.needed_edges:
                if final == "/" + name and soname and soname != needed:
                    self.warnings.append(f"/{name}: DT_SONAME {soname} differs from DT_NEEDED {needed} of {req}")
        for x in self.extras:
            try:
                self.keep_path(x, "conservative extra (not proven by the tested run)", "conservative")
            except TrimError as e:
                self.warnings.append(f"extra {x}: {e}")
        # Parent directories of everything retained.
        for name in list(self.keep):
            parts = name.split("/")
            for i in range(1, len(parts)):
                d = "/".join(parts[:i])
                self.mark(d, "parent directory", self.keep[name]["class"])

    def chain(self, name):
        out, node, seen = [], name, set()
        while node in self.parent and node not in seen:
            seen.add(node)
            node = self.parent[node]
            out.append("/" + node)
        return out


# -------------------------------------------------------------------- output

def file_type(ar, name, closure):
    k = ar.kind(name)
    if k == "file":
        if name in closure.elf:
            return "elf-" + closure.elf[name]["type"]
        return "data"
    return k


def build_tar(ar, names, mtime):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.PAX_FORMAT) as out:
        for name in sorted(names):
            kind = ar.kind(name)
            ti = tarfile.TarInfo(name)
            ti.uid = ti.gid = 0
            ti.uname = ti.gname = "root"
            ti.mtime = mtime
            src = ar.entries.get(name)
            if kind == "dir":
                ti.type = tarfile.DIRTYPE
                ti.mode = (src.mode & 0o7777) if src is not None else 0o755
                out.addfile(ti)
            elif kind == "file":
                data = ar.data(name)
                ti.type, ti.mode, ti.size = tarfile.REGTYPE, src.mode & 0o7777, len(data)
                out.addfile(ti, io.BytesIO(data))
            elif kind == "symlink":
                ti.type, ti.mode, ti.linkname = tarfile.SYMTYPE, 0o777, src.linkname
                out.addfile(ti)
            elif kind in ("chr", "blk", "fifo"):
                ti.type = {"chr": tarfile.CHRTYPE, "blk": tarfile.BLKTYPE, "fifo": tarfile.FIFOTYPE}[kind]
                ti.mode, ti.devmajor, ti.devminor = src.mode & 0o7777, src.devmajor, src.devminor
                out.addfile(ti)
            else:
                raise TrimError(f"cannot write {name}: {kind}")
    return buf.getvalue()


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def gz_size(b):
    return len(gzip.compress(b, compresslevel=9, mtime=0))


def parse_process_log(text):
    modules = re.findall(r"Loading module '([^']+)'", text)
    renderer = re.findall(r"Using (\S+) renderer", text)
    cmd = re.findall(r"Command line: (.*)", text)
    return {"modules_loaded": modules, "renderer": renderer[0] if renderer else None,
            "command_line": cmd[0].strip() if cmd else None,
            "keyboard": "no" if "keyboard=no" in text else ("yes" if "keyboard=yes" in text else None)}


def run(args):
    ar = Archive(args.input)
    try:
        return _run(args, ar)
    finally:
        ar.tar.close()


def _run(args, ar):
    with open(args.input, "rb") as f:
        input_bytes = f.read()
    seeds = ([] if args.no_default_seeds else list(DEFAULT_SEEDS)) + list(args.seed or [])
    if not seeds:
        raise TrimError("no seeds")
    path_file = next((n for n in ar.entries if re.fullmatch(r"etc/ld-musl-[^/]+\.path", n)), None)
    if args.search_path:
        search, search_src = [d for d in args.search_path.split(":") if d], "--search-path"
    elif path_file:
        txt = ar.data(ar.resolve(path_file)[0]).decode()
        search, search_src = [d for d in re.split(r"[:\n]", txt) if d.strip()], "/" + path_file
    else:
        search, search_src = list(MUSL_DEFAULT_PATH), "musl built-in default (no etc/ld-musl-*.path in archive)"
    extras = list(DEFAULT_EXTRAS if not args.no_default_extras else []) + list(args.extra or [])

    cl = Closure(ar, seeds, search, extras)
    cl.run()

    packages, owner = [], {}
    db_info = None
    if args.package_db:
        with open(args.package_db, "rb") as f:
            db_bytes = f.read()
        packages, owner = parse_package_db(db_bytes.decode("utf-8"))
        in_archive = next((n for n in ("lib/apk/db/installed",) if n in ar.entries), None)
        db_info = {"path": os.path.relpath(args.package_db, ROOT).replace("\\", "/"), "sha256": sha256(db_bytes),
                   "packages": len(packages),
                   "matches_archive_lib_apk_db_installed":
                       (sha256(ar.data(in_archive)) == sha256(db_bytes)) if in_archive else None}

    # Licence notices shipped by packages that contribute retained files.
    contributing = sorted({p for n in cl.keep if ar.kind(n) not in ("dir",) for p in owner.get(n, [])})
    licence_files = []
    for name in ar.entries:
        if ar.kind(name) in ("file", "symlink") and LICENCE_RE.search(name):
            pk = owner.get(name, [])
            if any(p in contributing for p in pk):
                cl.mark(name, f"licence notice of package {','.join(pk)}", "proven")
                for i in range(1, len(name.split("/"))):
                    cl.mark("/".join(name.split("/")[:i]), "parent directory", "proven")
                licence_files.append("/" + name)

    status = "ok" if not (cl.errors or cl.missing) else "failed"
    log_info = None
    if args.process_log:
        with open(args.process_log, "rb") as f:
            log_bytes = f.read()
        log_info = parse_process_log(log_bytes.decode("utf-8", "replace"))
        log_info["path"] = os.path.relpath(args.process_log, ROOT).replace("\\", "/")
        log_info["sha256"] = sha256(log_bytes)
        unseeded = []
        for mod in log_info["modules_loaded"]:
            try:
                final = ar.resolve(mod)[0]
            except TrimError:
                final = None
            if final is None or final not in cl.keep:
                unseeded.append(mod)
        log_info["modules_not_in_closure"] = unseeded
        if unseeded:
            cl.errors.append(f"modules loaded in the process log but not retained: {unseeded}")
            status = "failed"

    pixman = {
        "archive_entries_matching_pixman": sorted("/" + n for n in ar.entries if "pixman" in n),
        "renderer_modules_in_archive": sorted("/" + n for n in ar.entries if re.search(r"renderer[^/]*\.so$", n)),
        "objects_needing_libpixman": sorted(r for r, needed, _ in cl.needed_edges if needed.startswith("libpixman")),
    }

    bulk = []
    for name in cl.keep:
        for label, pat in BULK_PATTERNS:
            if ar.kind(name) == "file" and re.search(pat, name):
                req = [r for r, _, f in cl.needed_edges if f == "/" + name]
                bulk.append({"path": "/" + name, "class": label, "needed_by": req, "chain": cl.chain(name)})

    data_candidates = []
    retained_libs = [n for n in cl.keep if n in cl.elf]
    for lib, prefix, why in DATA_CANDIDATES:
        users = [("/" + n) for n in retained_libs if n.rsplit("/", 1)[-1].startswith(lib)]
        if users:
            size = sum(ar.entries[n].size for n in ar.entries if (n == prefix or n.startswith(prefix + "/"))
                       and ar.kind(n) == "file")
            data_candidates.append({"data": "/" + prefix, "used_by": users, "bytes": size,
                                    "retained": prefix in cl.keep, "why": why})

    files = []
    for name in sorted(cl.keep):
        k = ar.kind(name)
        e = {"path": "/" + name, "type": file_type(ar, name, cl), "class": cl.keep[name]["class"],
             "reasons": cl.keep[name]["reasons"], "packages": owner.get(name, [])}
        if k == "file":
            d = ar.data(name)
            e.update(size=len(d), sha256=sha256(d), mode=oct(ar.entries[name].mode & 0o7777))
            if name in cl.elf:
                i = cl.elf[name]
                e["elf"] = {"needed": i["needed"], "soname": i["soname"], "interp": i["interp"],
                            "rpath": i["rpath"], "runpath": i["runpath"]}
                ch = cl.chain(name)
                if ch:
                    e["first_requested_via"] = ch
        elif k == "symlink":
            e["target"] = ar.entries[name].linkname
        elif k in ("chr", "blk"):
            e["device"] = [ar.entries[name].devmajor, ar.entries[name].devminor]
        if name in ar.implicit_dirs:
            e["synthesized"] = True
        files.append(e)

    retained_bytes = sum(f.get("size", 0) for f in files)
    total_bytes = sum(m.size for m in ar.entries.values() if m.isreg())
    pkg_by_name = {p["name"]: p for p in packages}
    manifest = OrderedDict()
    manifest["tool"] = {"name": "tools/image-trim/imagetrim.py", "version": TOOL_VERSION,
                        "python": "%d.%d" % sys.version_info[:2]}
    manifest["status"] = status
    manifest["input"] = {"path": os.path.relpath(args.input, ROOT).replace("\\", "/"), "sha256": sha256(input_bytes),
                         "bytes": len(input_bytes), "entries": len(ar.entries), "regular_file_bytes": total_bytes}
    manifest["package_db"] = db_info
    manifest["process_log"] = log_info
    manifest["seeds"] = seeds
    manifest["search_path"] = {"dirs": search, "source": search_src,
                               "rule": "requester RPATH/RUNPATH chain ($ORIGIN supported), then dirs (musl order)"}
    manifest["interpreters"] = {k: ["/" + x for x in v] for k, v in sorted(cl.interpreters.items())}
    manifest["errors"] = cl.errors
    manifest["missing"] = cl.missing
    manifest["ambiguous"] = cl.ambiguous
    manifest["warnings"] = sorted(set(cl.warnings))
    manifest["renderer_evidence"] = pixman
    manifest["bulk_libraries_retained"] = bulk
    manifest["data_candidates"] = data_candidates
    manifest["extras_requested"] = extras
    manifest["packages_contributing"] = [pkg_by_name.get(p, {"name": p}) for p in contributing]
    manifest["licence_files_retained"] = licence_files
    manifest["licence_note"] = ("Package licences are recorded as the SPDX expressions from the apk database (L:). "
                                "Alpine binary packages do not ship licence texts except where listed in "
                                "licence_files_retained; this archive does not contain full source licence texts.")
    manifest["dependency_edges"] = [{"requester": r, "needed": n, "resolved": f} for r, n, f in cl.needed_edges]
    manifest["files"] = files
    manifest["limits"] = [
        "Closure covers PT_INTERP and DT_NEEDED only. Libraries opened with dlopen() by the seeds' code are not "
        "discovered; dlopen modules must be listed as seeds (the process log is cross-checked for Weston modules).",
        "Non-ELF data reads cannot be proven from ELF metadata; see data_candidates and conservative entries.",
        "Programs from the archive were never executed; runtime success must be confirmed by the primary's QEMU check.",
    ]
    summary = {"retained_entries": len(files), "retained_regular_files": sum(1 for f in files if "size" in f),
               "retained_regular_bytes": retained_bytes, "removed_regular_bytes": total_bytes - retained_bytes}
    out_bytes = None
    if status == "ok":
        out_bytes = build_tar(ar, cl.keep, args.mtime)
        summary["output_tar_bytes"] = len(out_bytes)
        summary["output_tar_sha256"] = sha256(out_bytes)
        if not args.no_compress_estimate:
            gi, go = gz_size(input_bytes), gz_size(out_bytes)
            summary["gzip9_input_bytes"], summary["gzip9_output_bytes"] = gi, go
            summary["gzip9_saved_bytes"] = gi - go
        summary["uncompressed_tar_saved_bytes"] = len(input_bytes) - len(out_bytes)
    manifest["summary"] = summary
    return manifest, out_bytes


def write_atomic(path, data):
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, path)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--input", default=os.path.join(ROOT, "local/independent-os/desktop-packages.rootfs.tar"))
    p.add_argument("--package-db", default=os.path.join(ROOT, "local/independent-os/desktop-package-database.txt"))
    p.add_argument("--process-log", default=os.path.join(ROOT, "local/independent-os/qemu-20261127T033506Z.log"))
    p.add_argument("--seed", action="append", help="additional executable/module seed (absolute archive path)")
    p.add_argument("--no-default-seeds", action="store_true")
    p.add_argument("--search-path", help="colon-separated library dirs (default: archive musl path)")
    p.add_argument("--extra", action="append", help="additional non-ELF path to retain (conservative)")
    p.add_argument("--no-default-extras", action="store_true")
    p.add_argument("--output", default=os.path.join(ROOT, "local/image-trim/compositor-minimal.tar"))
    p.add_argument("--manifest", default=None, help="default: manifest.json next to --output")
    p.add_argument("--mtime", type=int, default=DEFAULT_MTIME)
    p.add_argument("--no-compress-estimate", action="store_true")
    args = p.parse_args(argv)
    for opt in ("package_db", "process_log"):
        if getattr(args, opt) in ("", "none"):
            setattr(args, opt, None)
    manifest_path = args.manifest or os.path.join(os.path.dirname(os.path.abspath(args.output)), "manifest.json")
    try:
        manifest, out = run(args)
    except InputError as e:
        print(f"ERROR invalid input archive: {e}", file=sys.stderr)
        return 2
    except TrimError as e:
        print(f"ERROR {e}", file=sys.stderr)
        return 1
    text = json.dumps(manifest, indent=2, sort_keys=False) + "\n"
    if out is not None:
        write_atomic(args.output, out)
    elif os.path.exists(args.output):
        os.remove(args.output)  # never leave a stale archive next to a failed manifest
    write_atomic(manifest_path, text.encode())
    s = manifest["summary"]
    for m in manifest["missing"]:
        print(f"MISSING {m['needed']} needed by {m['requester']}", file=sys.stderr)
    for e in manifest["errors"]:
        print(f"ERROR {e}", file=sys.stderr)
    for a in manifest["ambiguous"]:
        print(f"AMBIGUOUS {a['needed']} for {a['requester']}: chose {a['chosen']}, shadowed {a['shadowed']}")
    print(f"STATUS {manifest['status']} entries={s['retained_entries']} files={s['retained_regular_files']} "
          f"bytes={s['retained_regular_bytes']} output={args.output if out is not None else '(not written)'}")
    if out is not None:
        print(f"OUTPUT sha256={s['output_tar_sha256']} size={s['output_tar_bytes']}"
              + (f" gzip9={s['gzip9_output_bytes']} (input gzip9={s['gzip9_input_bytes']})" if "gzip9_output_bytes" in s else ""))
    print(f"MANIFEST {manifest_path}")
    return 0 if manifest["status"] == "ok" else 1


if __name__ == "__main__":
    sys.exit(main())
