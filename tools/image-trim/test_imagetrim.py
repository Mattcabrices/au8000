#!/usr/bin/env python3
"""Fixture tests for imagetrim.py. Synthetic ELF32 ARM objects and tar archives
are built in memory; nothing is extracted to the host and nothing is executed.

Run: python -B tools/image-trim/test_imagetrim.py -v
"""
import io
import json
import os
import random
import struct
import sys
import tarfile
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import imagetrim  # noqa: E402

BASE_VA = 0x10000


def make_elf(needed=(), soname=None, interp=None, runpath=None, machine=40, elf_class=1, e_type=3,
             strtab_va=None, strsz=None, phoff=None, dyn_size=None, truncate=None, no_null=False):
    strtab = b"\0"
    offs = {}
    for s in list(needed) + [x for x in (soname, runpath) if x]:
        offs[s] = len(strtab)
        strtab += s.encode() + b"\0"
    dyn = [(1, offs[n]) for n in needed]
    if soname:
        dyn.append((14, offs[soname]))
    if runpath:
        dyn.append((29, offs[runpath]))
    nph = 3 if interp else 2
    hdr_end = 52 + nph * 32
    interp_b = (interp.encode() + b"\0") if interp else b""
    interp_off = hdr_end
    dyn_off = interp_off + len(interp_b)
    dyn_off += -dyn_off % 4
    dyn_entries = dyn + [(5, 0), (10, 0)]
    if not no_null:
        dyn_entries.append((0, 0))
    dyn_len = len(dyn_entries) * 8
    str_off = dyn_off + dyn_len
    total = str_off + len(strtab)
    dyn_entries = [(t, v) for t, v in dyn_entries]
    dyn_entries[len(dyn)] = (5, strtab_va if strtab_va is not None else BASE_VA + str_off)
    dyn_entries[len(dyn) + 1] = (10, strsz if strsz is not None else len(strtab))
    out = bytearray(total)
    ident = b"\x7fELF" + bytes([elf_class, 1, 1]) + b"\0" * 9
    out[0:16] = ident
    struct.pack_into("<HHIIIIIHHHHHH", out, 16, e_type, machine, 1, 0, phoff if phoff is not None else 52,
                     0, 0, 52, 32, nph, 40, 0, 0)
    ph = [(1, 0, BASE_VA, total, total), (2, dyn_off, BASE_VA + dyn_off,
                                          dyn_size if dyn_size is not None else dyn_len, dyn_len)]
    if interp:
        ph.append((3, interp_off, BASE_VA + interp_off, len(interp_b), len(interp_b)))
    for i, (t, off, va, fsz, msz) in enumerate(ph):
        struct.pack_into("<IIIIIIII", out, 52 + i * 32, t, off, va, va, fsz, msz, 5, 4)
    out[interp_off:interp_off + len(interp_b)] = interp_b
    for i, (t, v) in enumerate(dyn_entries):
        struct.pack_into("<iI", out, dyn_off + i * 8, t, v)
    out[str_off:str_off + len(strtab)] = strtab
    data = bytes(out)
    return data[:truncate] if truncate else data


INTERP = "/lib/ld-musl-armhf.so.1"


def base_entries():
    """A tiny musl-like layout: interpreter, libc symlink, weston seeds."""
    return [
        ("dir", "lib"), ("dir", "usr"), ("dir", "usr/bin"), ("dir", "usr/lib"), ("dir", "usr/lib/weston"),
        ("dir", "usr/lib/libweston-14"), ("dir", "dev"), ("dir", "tmp"),
        ("file", "lib/ld-musl-armhf.so.1", make_elf(soname="libc.musl-armv7.so.1")),
        ("sym", "lib/libc.musl-armv7.so.1", "ld-musl-armhf.so.1"),
        ("file", "usr/bin/weston", make_elf(["libexec_weston.so.0", "libc.musl-armv7.so.1"], interp=INTERP, e_type=3,
                                           runpath="/usr/lib/weston")),
        ("sym", "usr/lib/weston/libexec_weston.so.0", "libexec_weston.so.0.0.0"),
        ("file", "usr/lib/weston/libexec_weston.so.0.0.0",
         make_elf(["libweston-14.so.0", "libc.musl-armv7.so.1"], soname="libexec_weston.so.0")),
        ("sym", "usr/lib/libweston-14.so.0", "libweston-14.so.0.0.2"),
        ("file", "usr/lib/libweston-14.so.0.0.2", make_elf(["libpixman-1.so.0", "libc.musl-armv7.so.1"],
                                                           soname="libweston-14.so.0")),
        ("sym", "usr/lib/libpixman-1.so.0", "libpixman-1.so.0.46.4"),
        ("file", "usr/lib/libpixman-1.so.0.46.4", make_elf(["libc.musl-armv7.so.1"], soname="libpixman-1.so.0")),
        ("file", "usr/lib/libweston-14/headless-backend.so", make_elf(["libweston-14.so.0", "libc.musl-armv7.so.1"])),
        ("file", "usr/lib/weston/kiosk-shell.so", make_elf(["libweston-14.so.0", "libc.musl-armv7.so.1"],
                                                          runpath="$ORIGIN")),
        ("file", "usr/lib/libLLVM.so.20.1", make_elf(["libc.musl-armv7.so.1"], soname="libLLVM.so.20.1")),
        ("file", "usr/share/unused.txt", b"not needed\n"),
        ("chr", "dev/null", (1, 3)),
    ]


def build_tar(entries, order=None, mtime=12345, uid=1000):
    buf = io.BytesIO()
    items = list(entries)
    if order == "shuffle":
        random.Random(7).shuffle(items)
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.GNU_FORMAT) as t:
        for e in items:
            kind, name = e[0], e[1]
            ti = tarfile.TarInfo("./" + name)
            ti.mtime, ti.uid, ti.gid, ti.uname, ti.gname = mtime, uid, uid, "u", "g"
            if kind == "dir":
                ti.type, ti.mode = tarfile.DIRTYPE, 0o755
                t.addfile(ti)
            elif kind == "file":
                ti.size, ti.mode = len(e[2]), 0o755
                t.addfile(ti, io.BytesIO(e[2]))
            elif kind == "sym":
                ti.type, ti.linkname = tarfile.SYMTYPE, e[2]
                t.addfile(ti)
            elif kind == "hard":
                ti.type, ti.linkname = tarfile.LNKTYPE, e[2]
                t.addfile(ti)
            elif kind == "chr":
                ti.type, ti.devmajor, ti.devminor, ti.mode = tarfile.CHRTYPE, e[2][0], e[2][1], 0o666
                t.addfile(ti)
    return buf.getvalue()


class TrimCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="au8000-imagetrim-test-")
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def trim(self, entries, extra_args=(), name="in.tar", **tar_kw):
        path = os.path.join(self.dir, name)
        with open(path, "wb") as f:
            f.write(build_tar(entries, **tar_kw))
        out = os.path.join(self.dir, "out", name.replace(".tar", "-min.tar"))
        man = out + ".json"
        argv = ["--input", path, "--package-db", "none", "--process-log", "none", "--output", out,
                "--manifest", man, "--no-compress-estimate", "--no-default-extras"] + list(extra_args)
        import contextlib
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            code = imagetrim.main(argv)
        manifest = data = None
        if os.path.exists(man):
            with open(man, encoding="utf-8") as f:
                manifest = json.load(f)
        if os.path.exists(out):
            with open(out, "rb") as f:
                data = f.read()
        return code, manifest, data

    def names(self, data):
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            return [m.name for m in t.getmembers()]


class ElfParsing(unittest.TestCase):
    def test_valid(self):
        info = imagetrim.parse_elf(make_elf(["liba.so.1", "libb.so.2"], soname="libx.so.1", interp=INTERP,
                                            runpath="$ORIGIN/../lib"))
        self.assertEqual(info["needed"], ["liba.so.1", "libb.so.2"])
        self.assertEqual(info["soname"], "libx.so.1")
        self.assertEqual(info["interp"], INTERP)
        self.assertEqual(info["runpath"], ["$ORIGIN/../lib"])

    def test_malformed_bounds(self):
        cases = {
            "program headers past EOF": dict(phoff=10_000),
            "PT_DYNAMIC past EOF": dict(dyn_size=10_000),
            "DT_STRTAB not in PT_LOAD": dict(strtab_va=0x900000),
            "string table past segment": dict(strsz=10_000),
            "string offset outside DT_STRSZ": dict(strsz=3),
            "truncated file": dict(truncate=60),
            "not ARM": dict(machine=62),
            "ELF64": dict(elf_class=2),
            "no DT_NULL": dict(no_null=True, dyn_size=None),
        }
        for label, kw in cases.items():
            with self.subTest(label):
                data = make_elf(["liba.so.1", "libbbbbbbbbbbbbbbbbbb.so.1"], **kw)
                if label == "no DT_NULL":
                    data = make_elf(["liba.so.1"], no_null=True)
                with self.assertRaises(imagetrim.ElfError):
                    imagetrim.parse_elf(data)


class Closure(TrimCase):
    def test_real_layout_closure(self):
        code, m, data = self.trim(base_entries())
        self.assertEqual(code, 0, m and m["errors"])
        names = self.names(data)
        for want in ("usr/bin/weston", "lib/ld-musl-armhf.so.1", "lib/libc.musl-armv7.so.1",
                     "usr/lib/libpixman-1.so.0", "usr/lib/libpixman-1.so.0.46.4",
                     "usr/lib/weston/libexec_weston.so.0.0.0", "usr/lib", "usr"):
            self.assertIn(want, names)
        self.assertNotIn("usr/lib/libLLVM.so.20.1", names)
        self.assertNotIn("usr/share/unused.txt", names)
        self.assertEqual(names, sorted(names))
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            for mbr in t.getmembers():
                self.assertEqual((mbr.uid, mbr.gid, mbr.mtime), (0, 0, imagetrim.DEFAULT_MTIME))

    def test_missing_library_fails(self):
        entries = [e for e in base_entries() if not e[1].startswith("usr/lib/libpixman")]
        code, m, data = self.trim(entries)
        self.assertEqual(code, 1)
        self.assertIsNone(data, "no archive may be written when a dependency is missing")
        self.assertEqual(m["status"], "failed")
        self.assertEqual(m["missing"][0]["needed"], "libpixman-1.so.0")
        self.assertEqual(m["missing"][0]["requester"], "/usr/lib/libweston-14.so.0.0.2")

    def test_symlink_cycle_fails(self):
        entries = [e for e in base_entries() if not e[1].startswith("usr/lib/libpixman")]
        entries += [("sym", "usr/lib/libpixman-1.so.0", "libpixman-loop"),
                    ("sym", "usr/lib/libpixman-loop", "libpixman-1.so.0")]
        code, m, _ = self.trim(entries)
        self.assertEqual(code, 1)
        self.assertTrue(any("symlink loop" in e for e in m["errors"]), m["errors"])

    def test_malformed_elf_in_closure_fails(self):
        entries = [e for e in base_entries() if e[1] != "usr/lib/libpixman-1.so.0.46.4"]
        entries.append(("file", "usr/lib/libpixman-1.so.0.46.4", make_elf(["libc.musl-armv7.so.1"], strsz=10_000)))
        code, m, data = self.trim(entries)
        self.assertEqual(code, 1)
        self.assertIsNone(data)
        self.assertTrue(any("invalid ELF" in e and "libpixman" in e for e in m["errors"]), m["errors"])

    def test_absolute_symlinks_stay_inside_archive(self):
        entries = [e for e in base_entries() if not e[1].startswith("usr/lib/libpixman")]
        entries += [("dir", "opt"), ("dir", "opt/real"),
                    ("file", "opt/real/libpixman-1.so.0.46.4", make_elf(["libc.musl-armv7.so.1"])),
                    # absolute target and excessive '..' must resolve inside the archive root
                    ("sym", "usr/lib/libpixman-1.so.0", "/../../../../../../opt/real/libpixman-1.so.0.46.4")]
        code, m, data = self.trim(entries)
        self.assertEqual(code, 0, m["errors"])
        self.assertIn("opt/real/libpixman-1.so.0.46.4", self.names(data))
        # A link to a path that exists only on the host is missing, not followed.
        host_only = [e for e in entries if e[1] != "usr/lib/libpixman-1.so.0"]
        host_only.append(("sym", "usr/lib/libpixman-1.so.0", os.path.abspath(__file__).replace("\\", "/")))
        code, m, _ = self.trim(host_only, name="host.tar")
        self.assertEqual(code, 1)
        self.assertEqual(m["missing"][0]["needed"], "libpixman-1.so.0")

    def test_ambiguity_reported_musl_order(self):
        entries = base_entries() + [("file", "lib/libpixman-1.so.0", make_elf(["libc.musl-armv7.so.1"],
                                                                              soname="libpixman-1.so.0"))]
        code, m, data = self.trim(entries)
        self.assertEqual(code, 0)
        self.assertEqual(m["ambiguous"][0]["chosen"], "/lib/libpixman-1.so.0")
        self.assertIn("/usr/lib/libpixman-1.so.0", m["ambiguous"][0]["shadowed"])

    def test_bulk_dependency_retained_and_reported(self):
        entries = [e for e in base_entries() if e[1] != "usr/lib/libweston-14/headless-backend.so"]
        entries.append(("file", "usr/lib/libweston-14/headless-backend.so",
                        make_elf(["libweston-14.so.0", "libLLVM.so.20.1", "libc.musl-armv7.so.1"])))
        code, m, data = self.trim(entries)
        self.assertEqual(code, 0)
        self.assertIn("usr/lib/libLLVM.so.20.1", self.names(data))
        self.assertEqual(m["bulk_libraries_retained"][0]["needed_by"], ["/usr/lib/libweston-14/headless-backend.so"])

    def test_hardlink_rejected(self):
        code, _, data = self.trim(base_entries() + [("hard", "usr/lib/copy.so", "./usr/lib/libweston-14.so.0.0.2")])
        self.assertEqual(code, 2)
        self.assertIsNone(data)

    def test_traversal_entry_rejected(self):
        code, _, _ = self.trim(base_entries() + [("file", "usr/../../escape", b"x")])
        self.assertEqual(code, 2)

    def test_process_log_module_must_be_seeded(self):
        log = os.path.join(self.dir, "proc.log")
        with open(log, "w") as f:
            f.write("Loading module '/usr/lib/libweston-14/headless-backend.so'\n"
                    "Loading module '/usr/lib/libweston-14/gl-renderer.so'\n")
        entries = base_entries() + [("file", "usr/lib/libweston-14/gl-renderer.so", make_elf([]))]
        code, m, _ = self.trim(entries, ["--process-log", log])
        self.assertEqual(code, 1)
        self.assertEqual(m["process_log"]["modules_not_in_closure"], ["/usr/lib/libweston-14/gl-renderer.so"])

    def test_deterministic(self):
        _, m1, d1 = self.trim(base_entries(), name="a.tar")
        _, m2, d2 = self.trim(base_entries(), name="b.tar", order="shuffle", mtime=999999, uid=0)
        self.assertEqual(d1, d2, "member order, mtimes and owners of the input must not change the output")
        f1 = {f["path"]: f for f in m1["files"]}
        f2 = {f["path"]: f for f in m2["files"]}
        self.assertEqual(f1, f2)
        _, _, d3 = self.trim(base_entries(), name="c.tar")
        self.assertEqual(d1, d3)


if __name__ == "__main__":
    unittest.main()
