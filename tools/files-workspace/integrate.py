#!/usr/bin/env python3
"""Build the private Files-workspace integration copy and the unified diff.

Run in Arch WSL or on Windows (paths are derived from this file's location).
  integrate.py copy    snapshot live tools/ to local/files-workspace/base/tools and
                       create local/files-workspace/copy/tools with tvui-apps.h edited
  integrate.py patch   write userspace/files-workspace-integration.patch from base->copy
The edit is byte-exact on the CRLF file: three anchored replacements inside the
Files code of tvui-apps.h only (App-list/package code is not touched).
"""
import hashlib
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LOCAL = os.path.join(ROOT, "local", "files-workspace")
BASE = os.path.join(LOCAL, "base", "tools")
COPY = os.path.join(LOCAL, "copy", "tools")
PATCH = os.path.join(ROOT, "userspace", "files-workspace-integration.patch")


def sha(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


def edit(text):
    nl = b"\r\n" if b"\r\n" in text else b"\n"
    def L(*lines):
        return nl.join(l.encode() for l in lines)

    # 1. Files state and functions -> the workspace header.
    start = text.index(b"#define FILES_MAX 512")
    end = text.index(b"static void browser_open(void)")
    text = text[:start] + L(
        "/* Read-only Files panel: bounded model, toolbar, locations, previews.",
        " * State names (file_path, file_preview, file_preview_offset, ...) are kept. */",
        '#include "files-workspace/files-app.h"', "", "") + text[end:]

    # 2. Panel 5 key handling -> files_key().
    k0 = text.index(b"        if (key == 158 || key == 174 || key == 1) files_back();")
    k1 = text.index(L("            else if (key == 28 || key == 96) files_open();", "        }", "    }", ""), k0)
    k1 += len(L("            else if (key == 28 || key == 96) files_open();", "        }", ""))
    text = text[:k0] + L("        files_key(key);", "") + text[k1:]

    # 3. Panel 5 rendering -> files_render().
    r0 = text.index(b"        char shown[109]; snprintf(shown, sizeof shown, \"%.104s\", file_path);")
    tail = L('        draw_text(fb, 90, HEIGHT - 65, 2, "BACK: PARENT / APPS   HOME: EXIT", C_DIM);', "    }", "")
    r1 = text.index(tail, r0) + len(tail) - len(L("    }", ""))
    text = text[:r0] + L("        files_render(fb);", "") + text[r1:]
    return text


def make_copy():
    for d in (BASE, COPY):
        shutil.rmtree(os.path.dirname(d), ignore_errors=True)
    ignore = shutil.ignore_patterns("__pycache__", "*.pyc")
    shutil.copytree(os.path.join(ROOT, "tools"), BASE, ignore=ignore)
    shutil.copytree(BASE, COPY)
    src = os.path.join(COPY, "tvui-apps.h")
    data = open(src, "rb").read()
    new = edit(data)
    open(src, "wb").write(new)
    print("base tvui-apps.h", sha(os.path.join(BASE, "tvui-apps.h")))
    print("base tvui-prototype.c", sha(os.path.join(BASE, "tvui-prototype.c")))
    print("copy tvui-apps.h", sha(src), "CRLF" if b"\r\n" in new else "LF",
          "bare-LF lines:", new.replace(b"\r\n", b"").count(b"\n"))


def make_patch():
    out = subprocess.run(["git", "-c", "core.autocrlf=false", "diff", "--no-index", "--no-color",
                          os.path.join(BASE, "tvui-apps.h"), os.path.join(COPY, "tvui-apps.h")],
                         capture_output=True)
    if out.returncode not in (0, 1):
        sys.exit(out.stderr.decode())
    diff = out.stdout
    lines = diff.split(b"\n")
    fixed = []
    for line in lines:
        if line.startswith(b"diff --git "):
            line = b"diff --git a/tools/tvui-apps.h b/tools/tvui-apps.h"
        elif line.startswith(b"--- "):
            line = b"--- a/tools/tvui-apps.h"
        elif line.startswith(b"+++ "):
            line = b"+++ b/tools/tvui-apps.h"
        fixed.append(line)
    os.makedirs(os.path.dirname(PATCH), exist_ok=True)
    open(PATCH, "wb").write(b"\n".join(fixed))
    print("patch", PATCH, sha(PATCH), len(diff), "bytes")


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "copy":
        make_copy()
    elif cmd == "patch":
        make_patch()
    else:
        print(__doc__)
        sys.exit(2)
