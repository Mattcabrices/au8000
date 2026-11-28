#!/usr/bin/env python3
"""Build and run the AU8000 component tests reproducibly.

Runs inside Arch WSL; on Windows it re-launches itself through wsl.exe.
Every build/run has a bounded timeout; a timed-out test and every process it
spawned (including PTY shells in their own sessions) are killed. Logs and a
JSON summary go to local/build/component-runner/<UTC timestamp>/, and
local/build/component-runner/latest.json points at the newest run.

Configurations
  zig        zig cc -target x86_64-linux-musl -static -O1 -Wall -UNDEBUG
  zig-ubsan  zig + -fsanitize=undefined -fsanitize-trap=undefined
  gcc-asan   system gcc -O1 -g -fsanitize=address,undefined (glibc, dynamic)
  zig-asan   probe only: records whether zig can build ASan for musl

Exit status (highest applicable wins)
  0 every required step passed
  1 a test failed (assertion, FAIL line or non-zero exit)
  2 a required build failed
  3 a step timed out
  4 the environment is unusable (compiler missing, not on Linux)
Known open defects (KNOWN lines) are reported but only fail with --strict.

Usage: run-components.py [--config NAME]... [--strict] [--seed N]... [--tools DIR] [--list]
  --tools DIR  build the tests from another copy of tools/ (with tests/ inside),
               e.g. to verify a proposed patch; binaries get a runner-alt- prefix.
"""
import json
import os
import shutil
import signal
import subprocess
import sys
import time

ROOT = "/mnt/c/AU8000"
DISTRO = "archlinux"
ZIG = f"{ROOT}/local/toolchains/zig-0.17.1/zig"
BUILD = f"{ROOT}/local/build"
LOGROOT = f"{BUILD}/component-runner"
BUILD_TIMEOUT = 300
DEFAULT_SEEDS = ["1", "2", "12648430"]

BASE = ["-O1", "-Wall", "-UNDEBUG"]
CONFIGS = {
    "zig": {"cc": [ZIG, "cc", "-target", "x86_64-linux-musl", "-static"] + BASE, "required": True},
    "zig-ubsan": {"cc": [ZIG, "cc", "-target", "x86_64-linux-musl", "-static"] + BASE
                  + ["-fsanitize=undefined", "-fsanitize-trap=undefined"], "required": True},
    "gcc-asan": {"cc": ["gcc"] + BASE + ["-g", "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
                                         "-fno-sanitize-recover=undefined"],
                 "required": False, "needs": "gcc",
                 "env": {"ASAN_OPTIONS": "detect_leaks=1:abort_on_error=1:allow_user_segv_handler=0",
                         "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1"}},
}
PROBES = {
    "zig-asan": [ZIG, "cc", "-target", "x86_64-linux-musl", "-static", "-fsanitize=address"] + BASE,
}

# (name, source, extra cflags, run timeout seconds, takes seeds)
TESTS = [
    ("term-test", "tools/term-test.c", [], 60, False),                  # existing baseline
    ("test-tvui-apps", "tools/test-tvui-apps.c", [], 120, False),       # existing baseline
    ("term-regress", "tools/tests/term-regress.c", ["-DSTRICT"], 240, False),
    ("files-regress", "tools/tests/files-regress.c", ["-DSTRICT"], 120, False),
    ("component-extra", "tools/tests/component-extra.c", [], 240, True),
    ("workspace-integration", "tools/tests/workspace-integration.c", [], 60, False),
    ("package-catalog", "tools/tests/package-catalog.c", [], 60, False),
    ("input-fallback", "tools/tests/input-fallback.c", [], 60, False),
    ("captured-remote", "tools/tests/captured-remote.c", [], 60, False),
    ("gui-lifecycle", "tools/tests/gui-lifecycle.c", [], 60, False),
    ("shortcut-filter", "tools/tests/shortcut-filter.c", [], 60, False),
]


def reexec_in_wsl():
    return subprocess.call(["wsl.exe", "-d", DISTRO, "--", "python3",
                            f"{ROOT}/tools/tests/run-components.py"] + sys.argv[1:])


def descendants(pid):
    """All live descendants of pid, found through /proc ppid links."""
    children = {}
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        try:
            with open(f"/proc/{entry}/stat") as f:
                stat = f.read()
            ppid = int(stat[stat.rfind(")") + 2:].split()[1])
            children.setdefault(ppid, []).append(int(entry))
        except (OSError, ValueError, IndexError):
            pass
    out, todo = [], [pid]
    while todo:
        for c in children.get(todo.pop(), []):
            out.append(c)
            todo.append(c)
    return out


def run(cmd, timeout, env=None, cwd=ROOT):
    """Returns (status, output) where status is an int exit code or 'timeout'."""
    full_env = dict(os.environ, **(env or {}))
    start = time.monotonic()
    p = subprocess.Popen(cmd, cwd=cwd, env=full_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         start_new_session=True)
    try:
        out, _ = p.communicate(timeout=timeout)
        status = p.returncode
    except subprocess.TimeoutExpired:
        for pid in descendants(p.pid) + [p.pid]:
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        out, _ = p.communicate()
        status = "timeout"
    elapsed = time.monotonic() - start
    return status, out.decode("utf-8", "replace"), elapsed


def summarize_output(text):
    lines = text.splitlines()
    return {
        "fail_lines": [l for l in lines if l.startswith("FAIL")][:50],
        "known": [l for l in lines if l.startswith("KNOWN")],
        "fixed": sum(1 for l in lines if l.startswith("FIXED")),
        "skips": [l for l in lines if "SKIP" in l],
        "sanitizer": [l for l in lines if "Sanitizer" in l or "runtime error" in l][:20],
        "last": lines[-1] if lines else "",
    }


def main():
    if os.name == "nt":
        return reexec_in_wsl()
    if not sys.platform.startswith("linux"):
        print("ERROR: run inside Linux/WSL")
        return 4
    args = sys.argv[1:]
    configs, seeds, strict = [], [], False
    tools, prefix = f"{ROOT}/tools", "runner"
    while args:
        a = args.pop(0)
        if a == "--config" and args:
            configs.append(args.pop(0))
        elif a == "--seed" and args:
            seeds.append(args.pop(0))
        elif a == "--tools" and args:
            tools, prefix = os.path.abspath(args.pop(0)), "runner-alt"
        elif a == "--strict":
            strict = True
        elif a == "--list":
            for c in CONFIGS:
                print("config", c)
            for t in TESTS:
                print("test", t[0], t[1])
            return 0
        else:
            print(__doc__)
            return 4
    configs = configs or list(CONFIGS)
    seeds = seeds or DEFAULT_SEEDS
    for c in configs:
        if c not in CONFIGS:
            print(f"ERROR: unknown config {c}")
            return 4
    if not os.access(ZIG, os.X_OK):
        print(f"ERROR: compiler missing: {ZIG}")
        return 4

    run_id = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    logdir = f"{LOGROOT}/{run_id}"
    os.makedirs(logdir, exist_ok=True)
    summary = {"tools": tools, "run_id": run_id, "logdir": os.path.relpath(logdir, ROOT), "seeds": seeds, "strict": strict,
               "steps": [], "unavailable": []}
    worst = 0

    def record(step):
        nonlocal worst
        summary["steps"].append(step)
        code = {"pass": 0, "test-failed": 1, "build-failed": 2, "timeout": 3}.get(step["result"], 0)
        if step.get("required", True) or step["result"] == "timeout":
            worst = max(worst, code)
        known = f" known={len(step.get('known', []))}" if step.get("known") else ""
        print(f"{step['result'].upper():13} {step['config']:10} {step['test']:16} {step.get('seconds', 0):6.1f}s{known}  {step['log']}")

    for name, cmd in PROBES.items():
        status, out, secs = run(cmd + ["-o", f"{BUILD}/runner-probe-{name}", f"{ROOT}/tools/term-test.c"], BUILD_TIMEOUT)
        with open(f"{logdir}/probe-{name}.log", "w") as f:
            f.write(out)
        if status != 0:
            first = next((l for l in out.splitlines() if "error" in l.lower()), out.strip()[:200])
            summary["unavailable"].append({"check": name, "reason": first})
            print(f"UNAVAILABLE   {name:10} {first}")
        else:
            summary["unavailable"].append({"check": name, "reason": "probe build succeeded (not used)"})

    for cfg in configs:
        spec = CONFIGS[cfg]
        if spec.get("needs") and not shutil.which(spec["needs"]):
            summary["unavailable"].append({"check": cfg, "reason": f"{spec['needs']} not on PATH"})
            print(f"UNAVAILABLE   {cfg:10} {spec['needs']} not on PATH")
            continue
        for test, src, extra, timeout, takes_seeds in TESTS:
            binary = f"{BUILD}/{prefix}-{cfg}-{test}"
            log = f"{logdir}/{cfg}-{test}.log"
            step = {"config": cfg, "test": test, "source": src, "binary": os.path.relpath(binary, ROOT),
                    "log": os.path.relpath(log, ROOT), "required": spec["required"]}
            build_cmd = spec["cc"] + extra + ["-o", binary, f"{tools}/{src[len('tools/'):]}"]
            if spec["cc"][0] == "gcc":
                build_cmd.append("-lm")
            status, out, secs = run(build_cmd, BUILD_TIMEOUT)
            with open(log, "w") as f:
                f.write("$ " + " ".join(build_cmd) + "\n" + out)
            if status != 0:
                step.update(result="timeout" if status == "timeout" else "build-failed", seconds=secs)
                record(step)
                continue
            run_cmd = [binary] + ([x for s in seeds for x in ("--seed", s)] if takes_seeds else [])
            status, out, secs = run(run_cmd, timeout, env=spec.get("env"))
            with open(log, "a") as f:
                f.write("\n$ " + " ".join(run_cmd) + f"\n{out}\n[exit {status} after {secs:.1f}s]\n")
            info = summarize_output(out)
            step.update(info, exit=status, seconds=secs)
            if status == "timeout":
                step["result"] = "timeout"
            elif status != 0 or info["fail_lines"] or info["sanitizer"]:
                step["result"] = "test-failed"
            elif strict and info["known"]:
                step["result"] = "test-failed"
            else:
                step["result"] = "pass"
            record(step)

    summary["exit"] = worst
    with open(f"{logdir}/summary.json", "w") as f:
        json.dump(summary, f, indent=2)
    with open(f"{LOGROOT}/latest.json", "w") as f:
        json.dump(summary, f, indent=2)
    known = sorted({k for s in summary["steps"] for k in s.get("known", [])})
    for k in known:
        print("open:", k)
    print(f"RESULT exit={worst} steps={len(summary['steps'])} "
          f"pass={sum(s['result'] == 'pass' for s in summary['steps'])} logs={summary['logdir']}")
    return worst


if __name__ == "__main__":
    sys.exit(main())
