#!/usr/bin/env python3
"""Heuristic preflight: find enabled Kbuild objects whose source is missing.

Scans Makefiles/Kbuild under a kernel source tree, expands simple
obj-$(CONFIG_X) / obj-y / obj-m lists against a .config, and reports .o targets
with no corresponding .c/.S/.s file, directory or foo-y/foo-objs composite.

Usage: find-missing-objects.py SOURCE .config
This is a build-baseline aid, not a Kbuild replacement.
"""
import os
import re
import sys

SKIP_DIRS = {"Documentation", "scripts", "tools", "samples", "firmware", ".git"}

CONFIG_RE = re.compile(r"^(CONFIG_[A-Za-z0-9_]+)=([ym])$")
OBJ_RE = re.compile(r"^\s*obj-(?:\$\((CONFIG_[A-Za-z0-9_]+)\)|y|m)\s*[:+]?=\s*(.+)$")
COMPOSITE_RE = re.compile(r"^\s*([A-Za-z0-9_.-]+)-(?:y|objs)\s*[:+]?=\s*(.+)$")


def config_map(path):
    cfg = {}
    for line in open(path, encoding="utf-8", errors="replace"):
        m = CONFIG_RE.match(line.strip())
        if m:
            cfg[m.group(1)] = m.group(2)
    return cfg


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: find-missing-objects.py SOURCE .config")
    src, config = sys.argv[1], sys.argv[2]
    cfg = config_map(config)
    missing = []
    checked = 0
    for root, dirs, files in os.walk(src):
        dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
        if "Makefile" not in files and "Kbuild" not in files:
            continue
        makefile = os.path.join(root, "Makefile" if "Makefile" in files else "Kbuild")
        try:
            lines = open(makefile, encoding="utf-8", errors="replace").read().splitlines()
        except OSError:
            continue
        composites = set()
        for line in lines:
            m = COMPOSITE_RE.match(line)
            if m:
                composites.add(m.group(1) + ".o")
        for line in lines:
            m = OBJ_RE.match(line)
            if not m:
                continue
            conf, tokens = m.group(1), m.group(2)
            if conf and cfg.get(conf) not in ("y", "m"):
                continue
            for tok in tokens.split():
                checked += 1
                if tok.endswith("/") or "$(" in tok:
                    continue
                if not tok.endswith(".o"):
                    continue
                if tok in composites:
                    continue
                base = tok[:-2]
                path = os.path.join(root, base)
                candidates = [path + ext for ext in (".c", ".S", ".s")]
                if any(os.path.isfile(c) for c in candidates):
                    continue
                if os.path.isdir(path):
                    continue
                # Generated headers/objects (e.g. *.tab.o) are not C sources.
                missing.append(os.path.relpath(os.path.join(root, tok), src))
    print("checked %d object tokens, missing %d" % (checked, len(missing)))
    for item in missing:
        print(item)


if __name__ == "__main__":
    main()
