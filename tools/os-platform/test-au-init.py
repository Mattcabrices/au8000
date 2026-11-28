#!/usr/bin/env python3
"""Host lifecycle tests for au-init using the host-built binaries."""
import os
import select
import signal
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BUILD = os.environ.get("AU_PLATFORM_HOST_BUILD", os.path.join(ROOT, "local", "os-platform-hardening", "build", "host"))
INIT = os.path.join(BUILD, "au-init")
DEMO = os.path.join(BUILD, "au-demo")
FAILS = 0


def check(name, ok, detail=""):
    global FAILS
    print(("PASS " if ok else "FAIL ") + name + ((" " + detail) if detail else ""))
    if not ok:
        FAILS += 1


def write_config(path, app_args, shutdown="exit", idle=1):
    with open(path, "w", encoding="utf-8") as f:
        f.write("log /dev/stderr\n")
        f.write("shutdown %s\nshutdown_on_idle %d\n" % (shutdown, idle))
        f.write("app demo %s %s\n" % (DEMO, app_args))


def run_case(tmp, name, app_args, timeout=10):
    cfg = os.path.join(tmp, name + ".conf")
    write_config(cfg, app_args)
    return subprocess.run([INIT, "--sidecar", "--config", cfg], stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          timeout=timeout, text=True)


def main():
    for binary in (INIT, DEMO):
        if not os.access(binary, os.X_OK):
            sys.exit("missing host binary: %s (run sh tools/os-platform/build.sh)" % binary)
    with tempfile.TemporaryDirectory(prefix="au-init-test-") as tmp:
        r = run_case(tmp, "selftest", "--self-test --sleep-ms 50")
        out = r.stdout
        check("selftest-exit", r.returncode == 0, "rc=%d" % r.returncode)
        check("selftest-demo-ok", "AU_DEMO_OK" in out)
        check("selftest-init-start", "AU_INIT_START" in out)
        check("selftest-shutdown", "AU_INIT_EXIT" in out)
        check("selftest-capability", "CapEff:" in out)

        r = run_case(tmp, "restart", "--fail --sleep-ms 10")
        out = r.stdout
        check("restart-exit", r.returncode == 0, "rc=%d" % r.returncode)
        check("restart-three-starts", out.count("AU_DEMO_START") == 3,
              "starts=%d" % out.count("AU_DEMO_START"))
        check("restart-gave-up", "app_gave_up" in out)
        check("restart-shutdown", "AU_INIT_EXIT" in out)

        cfg = os.path.join(tmp, "launcher.conf")
        with open(cfg, "w", encoding="utf-8") as f:
            f.write("log /dev/stderr\n")
            f.write("launcher /bin/echo\n")
            f.write("shutdown exit\nshutdown_on_idle 1\n")
            f.write("app noop /bin/true\n")
        r = subprocess.run([INIT, "--sidecar", "--config", cfg], stdin=subprocess.DEVNULL,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=10, text=True)
        check("launcher-exit", r.returncode == 0, "rc=%d" % r.returncode)
        check("launcher-used", "launcher=1" in r.stdout)
        check("launcher-app-exit", "app_exit name=noop" in r.stdout)
        check("launcher-preserves-path-arg", "/bin/true" in r.stdout)

        cfg = os.path.join(tmp, "signal.conf")
        write_config(cfg, "--sleep-ms 5000")
        p = subprocess.Popen([INIT, "--sidecar", "--config", cfg], stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        lines = []
        started = threading.Event()

        def reader():
            for line in iter(p.stdout.readline, b""):
                text = line.decode("utf-8", "replace")
                lines.append(text)
                if "AU_DEMO_START" in text:
                    started.set()

        t = threading.Thread(target=reader, daemon=True)
        t.start()
        check("signal-demo-starts", started.wait(5))
        p.send_signal(signal.SIGTERM)
        try:
            rc = p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.kill()
            rc = None
        t.join(timeout=2)
        out = "".join(lines)
        check("signal-clean-exit", rc == 0, "rc=%s" % rc)
        check("signal-logged", "AU_INIT_SIGNAL" in out)
        check("signal-shutdown", "AU_INIT_EXIT" in out)
        check("signal-child-stopped", "app_stop" in out)

    print("RESULT %s failures=%d" % ("AU_INIT_HOST_TESTS_OK" if FAILS == 0
                                     else "AU_INIT_HOST_TESTS_FAILED", FAILS))
    return 0 if FAILS == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
