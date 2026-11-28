#!/usr/bin/env python3
"""Build a deterministic initramfs for the independent runtime slice.

Layout is minimal: au-init as /init, au-demo, BusyBox from local/downloads,
the example config and license/provenance notes. No TV firmware is involved.
"""
import gzip
import hashlib
import json
import os
import shutil
import stat
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
OUTPUT = os.path.join(ROOT, "local", "os-platform-hardening")
BUILD = os.path.join(OUTPUT, "build", "arm")
STAGE = os.path.join(OUTPUT, "initramfs-root")
OUT = os.path.join(OUTPUT, "au8000-os-platform.cpio.gz")
MANIFEST = os.path.join(OUTPUT, "initramfs-manifest.json")
BUSYBOX = os.path.join(ROOT, "local", "downloads", "busybox.static")
AUSYSTEM = os.path.join(ROOT, "local", "core-utils", "au-system-armv7")
CONFIG = os.path.join(ROOT, "tools", "os-platform", "au-init.conf")


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def check_arm_elf(path):
    with open(path, "rb") as f:
        ident = f.read(20)
    if ident[:4] != b"\x7fELF" or ident[4] != 1 or ident[5] != 1:
        raise SystemExit("%s is not a 32-bit little-endian ELF" % path)
    machine = struct.unpack("<H", ident[18:20])[0]
    if machine != 40:
        raise SystemExit("%s is not ARM (e_machine=%d)" % (path, machine))


def write_file(root, rel, source=None, data=None, mode=0o644):
    dst = os.path.join(root, rel)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if source is not None:
        shutil.copyfile(source, dst)
    else:
        with open(dst, "wb") as f:
            f.write(data)
    os.chmod(dst, mode)


def main():
    for path in (os.path.join(BUILD, "au-init"), os.path.join(BUILD, "au-demo"),
                 AUSYSTEM, BUSYBOX):
        if not os.path.isfile(path):
            sys.exit("missing input: %s" % path)
        check_arm_elf(path)

    if os.path.isdir(STAGE):
        shutil.rmtree(STAGE)
    for d in ("dev", "proc", "sys", "tmp", "bin", "etc", "licenses"):
        os.makedirs(os.path.join(STAGE, d))

    shutil.copyfile(os.path.join(BUILD, "au-init"), os.path.join(STAGE, "init"))
    os.chmod(os.path.join(STAGE, "init"), 0o755)
    write_file(STAGE, "bin/au-init", os.path.join(BUILD, "au-init"), mode=0o755)
    write_file(STAGE, "bin/au-demo", os.path.join(BUILD, "au-demo"), mode=0o755)
    write_file(STAGE, "bin/au-system", AUSYSTEM, mode=0o755)
    write_file(STAGE, "bin/busybox", BUSYBOX, mode=0o755)
    for applet in ("sh", "cat", "echo", "mount", "umount", "poweroff", "reboot",
                   "dmesg", "ls", "sleep"):
        target = os.path.join(STAGE, "bin", applet)
        if not os.path.lexists(target):
            os.symlink("busybox", target)

    write_file(STAGE, "etc/au-init.conf", CONFIG, mode=0o644)
    write_file(STAGE, "etc/os-release", data=(
        'NAME="AU8000 OS Platform"\n'
        'ID=au8000-os-platform\n'
        'VERSION="0.1-demo"\n'
        'PRETTY_NAME="AU8000 independent runtime slice (QEMU demo)"\n'
    ).encode(), mode=0o644)
    write_file(STAGE, "licenses/BUSYBOX.txt", data=(
        "BusyBox 1.37.0-r20 static ARM binary\n"
        "Source: Alpine Linux aarch64/armv7 package busybox-static-1.37.0-r20\n"
        "License: GPL-2.0; source: https://git.busybox.net/busybox/\n"
        "This is an unmodified binary from local/downloads/busybox.static.\n"
        "SHA-256: %s\n" % sha(BUSYBOX)
    ).encode(), mode=0o644)
    write_file(STAGE, "licenses/README.txt", data=(
        "au-init and au-demo are project sources under tools/os-platform/.\n"
        "No separate license is declared for this local demonstration slice.\n"
        "au-system is the existing project utility from tools/core-utils/\n"
        "(source SHA-256 453570b53fe187f95d54446d70d80d66a2e60f64f7a43f1fd1fcfa86c5ec4e80).\n"
        "BusyBox is GPL-2.0; see BUSYBOX.txt. The ARM binaries are statically\n"
        "linked with musl via the pinned zig toolchain.\n"
    ).encode(), mode=0o644)

    entries = []

    def add(name, mode, data=b"", nlink=1):
        entries.append((name, mode, data, nlink))

    add(".", 0o040755, b"", 2)
    for d in ("bin", "dev", "etc", "licenses", "proc", "sys", "tmp"):
        add(d, 0o040755, b"", 2)
    for root, dirs, files in os.walk(STAGE):
        dirs.sort()
        files.sort()
        for name in files:
            full = os.path.join(root, name)
            rel = os.path.relpath(full, STAGE).replace(os.sep, "/")
            st = os.lstat(full)
            if stat.S_ISLNK(st.st_mode):
                add(rel, 0o120777, os.readlink(full).encode(), 1)
            else:
                with open(full, "rb") as f:
                    data = f.read()
                mode = 0o100755 if st.st_mode & 0o111 else 0o100644
                add(rel, mode, data, 1)
    entries.sort(key=lambda e: (e[0].count("/"), e[0]))

    out = bytearray()
    ino = 1
    for name, mode, data, nlink in entries:
        name_b = name.encode() + b"\0"
        header = ("070701" +
                  "".join("%08X" % x for x in (
                      ino, mode, 0, 0, nlink, 0, len(data), 0, 0, 0, 0,
                      len(name_b), 0))).encode()
        if len(header) != 110:
            raise SystemExit("bad cpio header length")
        out += header + name_b
        out += b"\0" * ((4 - (len(header) + len(name_b)) % 4) % 4)
        out += data
        out += b"\0" * ((4 - len(data) % 4) % 4)
        ino += 1
    trailer = b"TRAILER!!!\0"
    header = ("070701" +
              "".join("%08X" % x for x in (
                  ino, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, len(trailer), 0))).encode()
    out += header + trailer
    out += b"\0" * ((4 - (len(header) + len(trailer)) % 4) % 4)

    with open(OUT, "wb") as raw:
        with gzip.GzipFile(fileobj=raw, mode="wb", compresslevel=9,
                           mtime=0, filename="") as gz:
            gz.write(bytes(out))

    manifest = {
        "schema": "au8000.os-platform.initramfs/1",
        "hardware_target": "QEMU virt ARMv7 ONLY",
        "tv_boot_tested": False,
        "initramfs": {"path": os.path.relpath(OUT, ROOT), "sha256": sha(OUT),
                      "size": os.path.getsize(OUT)},
        "files": {name: hashlib.sha256(data).hexdigest()
                  for name, mode, data, nlink in entries if data},
        "busybox": {"path": os.path.relpath(BUSYBOX, ROOT), "sha256": sha(BUSYBOX)},
        "binaries": {
            "au-init": {"path": os.path.relpath(os.path.join(BUILD, "au-init"), ROOT),
                         "sha256": sha(os.path.join(BUILD, "au-init"))},
            "au-demo": {"path": os.path.relpath(os.path.join(BUILD, "au-demo"), ROOT),
                         "sha256": sha(os.path.join(BUILD, "au-demo"))},
            "au-system": {"path": os.path.relpath(AUSYSTEM, ROOT),
                           "sha256": sha(AUSYSTEM)},
        },
    }
    with open(MANIFEST, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    print("initramfs %s bytes sha256=%s" %
          (manifest["initramfs"]["size"], manifest["initramfs"]["sha256"]))
    print("entries %d; manifest %s" % (len(entries), os.path.relpath(MANIFEST, ROOT)))


if __name__ == "__main__":
    main()
