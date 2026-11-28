#!/usr/bin/env python3
"""GUI focus / input handoff regression runner (brief CLAUDE-GUI-FOCUS1127.md).

Run in Arch WSL as root (private mount namespaces); on Windows it re-launches
itself through wsl.exe.

  python3 tools/gui-focus-tests/run-gui-focus.py [--patch FILE] [--skip-asan] [--skip-real]

Steps (everything private; no shared binary or host file is replaced):
  1. Snapshot the launcher's exact quoted-include closure with
     tools/userspace_sources.py into local/gui-focus-tests/<run>/src (hashes
     recorded), plus the GUI SDK Text Viewer sources; optionally apply a
     proposed fix (--patch) to the snapshot only.
  2. Build into the run directory: unit tier (zig UBSan-trap, gcc ASan+UBSan),
     launcher (zig UBSan-trap) and Text Viewer (zig) for the real tier, and
     ARM static compiles of launcher and unit test.
  3. Stage fixtures: a private /opt package tree (fixture entries, catalog,
     copy of the hash-pinned loader) and a test-only dotnet shim; every
     process that needs them runs through sandbox.sh in its own namespace.
  4. Unit tier (unit-handoff.c), then real tier (real_tier.py): production
     launcher + two-client focus compositor + real SDK Text Viewer child.

Cases tagged [DEFECT-..] assert the correct behaviour; a reproduced defect is
a FAIL. Exit: 0 all pass; 1 any FAIL (defects included); 2 build/setup error.
Logs: local/gui-focus-tests/<UTC run id>/ and local/gui-focus-tests/latest.json
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, HERE)
from userspace_sources import source_hashes  # noqa: E402

ZIG = f"{ROOT}/local/toolchains/zig-0.17.1/zig"
LOADER = f"{ROOT}/vendor/SamPwn/vendor/tizenhbc/dist/hbc-srv/elf-run/elf-run.dll"
LOADER_SHA = "e0ccf81720d49b0b52157c5a8453b187613b78336a429f172896c5d5a0acc046"
SDK = ["tools/gui-app-sdk/auwl.c", "tools/gui-app-sdk/auwl.h", "tools/gui-app-sdk/auwl-draw.h",
       "tools/gui-app-sdk/auwl-fb.h", "tools/gui-app-sdk/examples/textview.c",
       "tools/gui-app-sdk/examples/textview-model.c", "tools/gui-app-sdk/examples/textview-model.h"]
PKG = "/opt/usr/local/au8000/apps/packages"
CATALOG = "/opt/usr/local/au8000/apps/active"
NS_LOADER = "/opt/usr/local/au8000/runtime/elf-run.dll"
UBSAN = ["-fsanitize=undefined", "-fsanitize-trap=undefined"]


def sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def run(cmd, timeout, **kw):
    try:
        p = subprocess.run(cmd, capture_output=True, timeout=timeout, **kw)
        return p.returncode, (p.stdout + p.stderr).decode("utf-8", "replace")
    except subprocess.TimeoutExpired as e:
        out = ((e.stdout or b"") + (e.stderr or b"")).decode("utf-8", "replace")
        return "timeout", out


def snapshot(outdir, patch):
    src = os.path.join(outdir, "src")
    hashes = source_hashes(os.path.join(ROOT, "tools/tvui-prototype.c"), ROOT)
    for rel in list(hashes) + SDK + ["tools/gui-focus-tests/unit-handoff.c", "tools/gui-focus-tests/unit-lifecycle.c"]:
        dst = os.path.join(src, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(os.path.join(ROOT, rel), dst)
    info = {"launcher_closure_sha256": hashes, "sdk_sha256": {r: sha(os.path.join(ROOT, r)) for r in SDK},
            "unit_test_sha256": sha(os.path.join(HERE, "unit-handoff.c")),
            "lifecycle_test_sha256": sha(os.path.join(HERE, "unit-lifecycle.c"))}
    if patch:
        # Not `git apply`: the run directory lies inside the project's git work tree,
        # where git apply resolves paths from the repository root and silently skips.
        before = {r: sha(os.path.join(src, r)) for r in hashes}
        rc, out = run(["patch", "-p1", "--binary", "--no-backup-if-mismatch", "-i", os.path.abspath(patch)], 60, cwd=src)
        changed = [r for r in hashes if sha(os.path.join(src, r)) != before[r]]
        if rc == 0 and not changed:
            rc, out = 1, out + "\npatch reported success but changed no snapshot file"
        info["patch_changed_files"] = changed
        info["patch"] = {"file": os.path.relpath(os.path.abspath(patch), ROOT), "sha256": sha(patch),
                         "applied": rc == 0, "log": out[-500:]}
        if rc != 0:
            raise RuntimeError("patch failed: " + out[-500:])
        info["patched_sha256"] = {r: sha(os.path.join(src, r)) for r in hashes if os.path.exists(os.path.join(src, r))}
    return src, info


def build(src, bdir, log):
    jobs = {
        "unit-ubsan": ([ZIG, "cc", "-target", "x86_64-linux-musl", "-static", "-O1", "-Wall", "-UNDEBUG"] + UBSAN,
                       ["tools/gui-focus-tests/unit-handoff.c"]),
        "launcher-ubsan": ([ZIG, "cc", "-target", "x86_64-linux-musl", "-static", "-O1", "-Wall", "-UNDEBUG"] + UBSAN,
                           ["tools/tvui-prototype.c"]),
        "textview": ([ZIG, "cc", "-target", "x86_64-linux-musl", "-static", "-O1", "-Wall",
                      "-I", f"{src}/tools", "-I", f"{src}/tools/gui-app-sdk"],
                     ["tools/gui-app-sdk/auwl.c", "tools/gui-app-sdk/examples/textview-model.c",
                      "tools/gui-app-sdk/examples/textview.c"]),
        "unit-asan": (["gcc", "-O1", "-g", "-Wall", "-UNDEBUG", "-fno-omit-frame-pointer",
                       "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"],
                      ["tools/gui-focus-tests/unit-handoff.c"]),
        "launcher-armv7": ([ZIG, "cc", "-target", "arm-linux-musleabihf", "-static", "-O2", "-Wall", "-UNDEBUG"],
                           ["tools/tvui-prototype.c"]),
        "unit-armv7": ([ZIG, "cc", "-target", "arm-linux-musleabihf", "-static", "-O2", "-Wall", "-UNDEBUG"],
                       ["tools/gui-focus-tests/unit-handoff.c"]),
        "life-ubsan": ([ZIG, "cc", "-target", "x86_64-linux-musl", "-static", "-O1", "-Wall", "-UNDEBUG"] + UBSAN,
                       ["tools/gui-focus-tests/unit-lifecycle.c"]),
        "life-asan": (["gcc", "-O1", "-g", "-Wall", "-UNDEBUG", "-fno-omit-frame-pointer",
                       "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"],
                      ["tools/gui-focus-tests/unit-lifecycle.c"]),
        "life-armv7": ([ZIG, "cc", "-target", "arm-linux-musleabihf", "-static", "-O2", "-Wall", "-UNDEBUG"],
                       ["tools/gui-focus-tests/unit-lifecycle.c"]),
    }
    results = {}
    for name, (cc, sources) in jobs.items():
        if cc[0] == "gcc" and not shutil.which("gcc"):
            results[name] = {"status": "unavailable", "reason": "gcc not on PATH"}
            continue
        out = os.path.join(bdir, name)
        cmd = cc + ["-o", out] + [f"{src}/{s}" for s in sources] + (["-lm"] if cc[0] == "gcc" else [])
        rc, text = run(cmd, 300)
        with open(os.path.join(log, f"build-{name}.log"), "w") as f:
            f.write("$ " + " ".join(cmd) + "\n" + text + f"\n[exit {rc}]\n")
        results[name] = {"status": "ok" if rc == 0 else "failed", "cmd": " ".join(cmd),
                         "sha256": sha(out) if rc == 0 else None,
                         "warnings": text.count("warning:")}
        print(f"BUILD {name:15} {results[name]['status']} warnings={results[name]['warnings']}", flush=True)
    return results


def stage(textview):
    """Fixture tree for sandbox.sh: STAGE/bin/dotnet and STAGE/root/opt/... (private /opt)."""
    st = tempfile.mkdtemp(prefix="au8000-gf-stage-")
    os.makedirs(f"{st}/bin")
    with open(f"{st}/bin/dotnet", "w") as f:
        # Test-only stand-in for the TV's managed loader: argv = LOADER ENTRY ARGS...
        f.write('#!/bin/sh\nshift\nexec "$@"\n')
    os.chmod(f"{st}/bin/dotnet", 0o755)
    opt = f"{st}/root"   # private root tree; sandbox.sh copies root/opt to the private /opt
    os.makedirs(f"{opt}{CATALOG}")
    os.makedirs(os.path.dirname(f"{opt}{NS_LOADER}"))
    shutil.copyfile(LOADER, f"{opt}{NS_LOADER}")
    assert sha(f"{opt}{NS_LOADER}") == LOADER_SHA, "pinned loader hash mismatch"
    entries = {
        "gf-gui": ("gui", "#!/bin/sh\nexec sleep 30\n", ""),
        "gf-short": ("gui", "#!/bin/sh\nsleep 0.3\n", ""),
        "gf-fail": ("gui", "#!/bin/sh\necho GF_FAIL_START >&2\nexit 3\n", ""),
        "gf-cli": ("cli", "#!/bin/sh\necho GF_CLI_RAN\n", ""),
        "gf-ignoreterm": ("gui", "#!/bin/sh\ntrap '' TERM\nexec sleep 30\n", ""),
        # Ignores TERM during a slow start (like a managed runtime still loading),
        # then becomes the real Text Viewer.
        "gf-slowstart": ("gui", f"#!/bin/sh\ntrap '' TERM\nsleep 1.5\nexec {PKG}/gf-text-1.0/bin/gf-text \"$@\"\n",
                         f"{PKG}/gf-text-1.0/share/doc.txt"),
        # Real Text Viewer with SIGTERM blocked (a hung app): it maps and runs,
        # and only the launcher's 500 ms SIGKILL can end it.
        "gf-stubborn": ("gui", "#!/bin/sh\nexec /usr/bin/python3 -c 'import signal,os,sys;"
                               "signal.pthread_sigmask(signal.SIG_BLOCK,{signal.SIGTERM});"
                               f"os.execv(sys.argv[1],sys.argv[1:])' {PKG}/gf-text-1.0/bin/gf-text \"$@\"\n",
                        f"{PKG}/gf-text-1.0/share/doc.txt"),
        "gf-text": ("gui", None, f"{PKG}/gf-text-1.0/share/doc.txt"),
    }
    for pid, (kind, script, args) in entries.items():
        d = f"{opt}{PKG}/{pid}-1.0/bin"
        os.makedirs(d)
        entry = f"{d}/{pid}"
        if script is None:
            shutil.copyfile(textview, entry)
            os.makedirs(f"{opt}{PKG}/{pid}-1.0/share")
            with open(f"{opt}{PKG}/{pid}-1.0/share/doc.txt", "w") as f:
                f.write("".join(f"line {i:03d} of the GUI focus fixture\n" for i in range(200)))
        else:
            with open(entry, "w") as f:
                f.write(script)
        os.chmod(entry, 0o755)
        with open(f"{opt}{CATALOG}/{pid}.app", "w") as f:
            f.write(f"AUAPP1\nid={pid}\nname=GF {pid}\ndescription=GUI focus fixture {pid}\n"
                    f"entry={PKG}/{pid}-1.0/bin/{pid}\nsha256={sha(entry)}\nkind={kind}\n"
                    + (f"arguments={args}\n" if args else ""))
    return st


def sandbox_env(extra=()):
    return ["env", "-i", "PATH=/usr/bin:/bin", f"AU8000_LOADER={NS_LOADER}", f"AU8000_APP_CATALOG={CATALOG}",
            "TZ=UTC"] + list(extra)


def run_unit(binary, st, log, name, env_extra=()):
    cmd = ["sh", f"{HERE}/sandbox.sh", st] + sandbox_env(env_extra) + [binary]
    rc, out = run(cmd, 180)
    with open(os.path.join(log, f"{name}.log"), "w") as f:
        f.write("$ " + " ".join(cmd) + "\n" + out + f"\n[exit {rc}]\n")
    cases = []
    for line in out.splitlines():
        if line.startswith("CASE "):
            parts = line.split(" ", 3)
            cases.append({"tier": "unit", "build": name, "id": parts[1], "pass": parts[2] == "PASS",
                          "text": parts[3] if len(parts) > 3 else ""})
    sanitizer = any(k in out for k in ("AddressSanitizer", "LeakSanitizer", "runtime error"))
    return rc, cases, sanitizer, out


def main():
    if os.name == "nt":
        return subprocess.call(["wsl.exe", "-d", "archlinux", "--", "python3",
                                "/mnt/c/AU8000/tools/gui-focus-tests/run-gui-focus.py"] + sys.argv[1:])
    args, patch, skip_asan, skip_real = sys.argv[1:], None, False, False
    while args:
        a = args.pop(0)
        if a == "--patch" and args:
            patch = args.pop(0)
        elif a == "--skip-asan":
            skip_asan = True
        elif a == "--skip-real":
            skip_real = True
        else:
            print(__doc__)
            return 2
    if os.geteuid() != 0:
        print("needs root in WSL for private mount namespaces")
        return 2
    run_id = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()) + ("-patched" if patch else "")
    outdir = f"{ROOT}/local/gui-focus-tests/{run_id}"
    log = f"{outdir}/logs"
    bdir = f"{outdir}/bin"
    os.makedirs(log)
    os.makedirs(bdir)
    summary = {"run_id": run_id, "started_utc": run_id[:16]}
    try:
        src, info = snapshot(outdir, patch)
    except RuntimeError as e:
        print("SETUP ERROR", e)
        return 2
    summary.update(info)
    builds = build(src, bdir, log)
    summary["builds"] = builds
    needed = ["unit-ubsan", "life-ubsan", "launcher-ubsan", "textview"]
    if any(builds[n]["status"] != "ok" for n in needed):
        json.dump(summary, open(f"{outdir}/summary.json", "w"), indent=2)
        print("BUILD ERROR (see logs)")
        return 2
    st = stage(f"{bdir}/textview")
    cases = []
    try:
        unit_builds = ["unit-ubsan", "life-ubsan"] + ([] if skip_asan else
                       [n for n in ("unit-asan", "life-asan") if builds[n]["status"] == "ok"])
        for name in unit_builds:
            env = ["ASAN_OPTIONS=detect_leaks=1:exitcode=99", "UBSAN_OPTIONS=halt_on_error=1"] if "asan" in name else []
            rc, cs, san, out = run_unit(f"{bdir}/{name}", st, log, name, env)
            if san:
                cs.append({"tier": "unit", "build": name, "id": "SANITIZER", "pass": False,
                           "text": "sanitizer report in output"})
            if rc == "timeout":
                cs.append({"tier": "unit", "build": name, "id": "TIMEOUT", "pass": False, "text": "unit tier timed out"})
            cases += cs
            print(f"UNIT {name}: {sum(c['pass'] for c in cs)}/{len(cs)} pass (exit {rc})", flush=True)
        if not skip_real:
            import real_tier
            rcases = real_tier.run_all(launcher=f"{bdir}/launcher-ubsan", textview=f"{bdir}/textview", stage=st,
                                       sandbox=f"{HERE}/sandbox.sh", env=sandbox_env(), logdir=f"{log}/real")
            cases += rcases
    finally:
        shutil.rmtree(st, ignore_errors=True)
    summary["cases"] = cases
    leftovers = [d for d in os.listdir("/tmp") if d.startswith("au8000-gf-")]
    summary["cleanup"] = {"tmp_left": leftovers}
    fails = [c for c in cases if not c["pass"]]
    summary["exit"] = 1 if fails or leftovers else 0
    for path in (f"{outdir}/summary.json", f"{ROOT}/local/gui-focus-tests/latest.json"):
        json.dump(summary, open(path, "w"), indent=2)
    print("----")
    for c in cases:
        tag = "DEFECT" if "[DEFECT" in c["text"] and not c["pass"] else ("PASS" if c["pass"] else "FAIL")
        print(f"{tag:6} {c['tier']:4} {c['build']:12} {c['id']:5} {c['text']}")
    print(f"CLEANUP tmp_left={len(leftovers)}")
    print(f"RESULT exit={summary['exit']} cases={len(cases)} pass={len(cases) - len(fails)} "
          f"defects_reproduced={sum('[DEFECT' in c['text'] for c in fails)} logs={os.path.relpath(outdir, ROOT)}")
    return summary["exit"]


if __name__ == "__main__":
    sys.exit(main())
