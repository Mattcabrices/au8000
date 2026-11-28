#!/usr/bin/env python3
"""Host integration tests for the AU8000 control socket on a private patched copy.

Copies the live UI sources and tools/app-control/ into a temporary tree,
applies userspace/app-control-integration.patch there (live files are never
touched), builds the integrated UI and au8000-ctl, and runs the real
application against the fake compositor from tools/tests/wayland. Every case
uses its own 0700 temporary directory, bounded timeouts and process cleanup.

Usage (Arch WSL, or from Windows: re-launches itself through wsl.exe):
  python3 tools/app-control/test_appctl.py [--build zig|asan|all] [--case NAME]... [--mutants] [--tools DIR] [--list]
Exit: 0 all pass; 1 a case failed; 2 build/patch failed; 4 usage/environment.
Logs: local/app-control/<UTC timestamp>/ and local/app-control/latest.json
"""
import glob
import hashlib
import json
import os
import queue
import shlex
import shutil
import signal
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools", "tests", "wayland"))
import appctl  # noqa: E402
from appctl import SocketTransport, ControlError, frame, parse_kv, parse_output, output_payload  # noqa: E402
from wlfake import FakeCompositor  # noqa: E402

ZIG = f"{ROOT}/local/toolchains/zig-0.17.1/zig"
PATCH = f"{ROOT}/userspace/app-control-integration.patch"
SOURCES = ["tvui-prototype.c", "tvui-overview.h", "tvui-apps.h", "tvui-terminal.h", "font8x8_basic.h"]
OWN = ["appctl.h", "appctl-tvui.h", "au8000-ctl.c", "appctl.py", "test_appctl.py"]
OUTROOT = f"{ROOT}/local/app-control"
RUN_PREFIX = f"au8000-appctl-{os.getpid()}-"

TOOLS = f"{ROOT}/tools"   # --tools DIR tests another (e.g. patched) copy of the UI sources
GLOBALS = [("wl_compositor", 4), ("wl_shm", 1), ("xdg_wm_base", 1), ("wl_seat", 5)]
LITERAL = "it's \"quoted\" $HOME `echo nope` $(echo no) \\back  two  spaces ; & | < > * ? ~ # %s"
VOLATILE = {"loop_ticks", "frames", "requests"}
# Intentionally broken copies (applied to the temporary tree only); each must make a case fail.
MUTANTS = {
    "no-busy-check": ("tools/app-control/appctl-tvui.h",
                      "return fg > 0 && shell > 0 && fg != shell ? fg : 0;", "(void)fg; (void)shell; return 0;",
                      "busy-interrupt-responsive"),
    "inherit-sockets": ("tools/app-control/appctl.h",
                        "SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK", "SOCK_STREAM | SOCK_NONBLOCK",
                        "inheritance-lifecycle"),
    "unlink-any-path": ("tools/app-control/appctl.h",
                        "if (!lstat(appctl.path, &st) && S_ISSOCK(st.st_mode) && st.st_dev == appctl.dev && st.st_ino == appctl.ino)",
                        "if (1)", "collisions-cleanup"),
}


def sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def run(cmd, timeout, **kw):
    try:
        p = subprocess.run(cmd, capture_output=True, timeout=timeout, **kw)
        return p.returncode, (p.stdout + p.stderr).decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        return "timeout", ""


# ------------------------------------------------------------------- builds

def build_all(logdir, which, mutant=None):
    src = tempfile.mkdtemp(prefix=RUN_PREFIX + "src-")
    info = {"source_tree": src, "builds": {}}
    try:
        os.makedirs(f"{src}/tools/app-control")
        # The UI plus every top-level header it may include (the set grows as primary integrates).
        for path in [f"{TOOLS}/tvui-prototype.c"] + sorted(glob.glob(f"{TOOLS}/*.h")):
            shutil.copy(path, f"{src}/tools/{os.path.basename(path)}")
        for s in OWN:
            shutil.copy(f"{HERE}/{s}", f"{src}/tools/app-control/{s}")
        # Other modules the live UI includes by relative path (e.g. primary's app-settings/).
        for sub in sorted(os.listdir(TOOLS)):
            # every source module folder the UI may include (platform-port, media-bridge, ...)
            if sub not in ("app-control", "tests", "__pycache__", "preview")                     and os.path.isdir(f"{TOOLS}/{sub}"):
                shutil.copytree(f"{TOOLS}/{sub}", f"{src}/tools/{sub}",
                                ignore=shutil.ignore_patterns("__pycache__"))
        live = open(f"{src}/tools/tvui-prototype.c", encoding="utf-8", errors="replace").read()
        if "appctl_tick()" in live and "TERM_OUTPUT_HOOK" in open(f"{src}/tools/tvui-terminal.h", errors="replace").read():
            rc, out = 0, "live sources already contain the control integration; testing them unpatched\n"
            info["patch"] = "already-integrated"
        else:
            rc, out = run(["git", "apply", "--whitespace=nowarn", PATCH], 60, cwd=src)  # handles the CRLF header
            info["patch"] = "applied"
        open(f"{logdir}/patch.log", "w").write(out)
        if rc != 0:
            info["error"] = "patch failed: " + out[-400:]
            return info
        info["patched_sha256"] = {s: sha(f"{src}/tools/{s}") for s in ("tvui-prototype.c", "tvui-terminal.h")}
        if mutant:
            rel, old, new, _ = MUTANTS[mutant]
            text = open(f"{src}/{rel}", encoding="utf-8").read()
            if old not in text:
                info["error"] = f"mutant {mutant}: pattern not found"
                return info
            open(f"{src}/{rel}", "w", encoding="utf-8").write(text.replace(old, new, 1))
            info["mutant"] = mutant
        zig = [ZIG, "cc", "-static", "-O1", "-Wall", "-UNDEBUG"]
        asan = ["gcc", "-O1", "-g", "-Wall", "-UNDEBUG", "-fno-omit-frame-pointer",
                "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
        jobs = {
            "zig": ("x86_64", zig[:2] + ["-target", "x86_64-linux-musl"] + zig[2:]),
            "asan": ("x86_64", asan),
            "armv7": ("arm", [ZIG, "cc", "-target", "arm-linux-musleabihf", "-static", "-O2", "-Wall", "-UNDEBUG"]),
        }
        for name, (arch, cc) in jobs.items():
            if which != "all" and name not in (which, "armv7"):
                continue
            if mutant and name != "zig":
                continue
            if name == "asan" and not shutil.which("gcc"):
                info["builds"][name] = {"unavailable": "gcc not on PATH"}
                continue
            entry = {}
            for target, source in (("tvui", "tools/tvui-prototype.c"), ("ctl", "tools/app-control/au8000-ctl.c")):
                out_bin = f"{logdir}/appctl-{name}{'-mutant-' + mutant if mutant else ''}-{target}"
                cmd = cc + ["-o", out_bin, f"{src}/{source}"] + (["-lm"] if name == "asan" else [])
                rc, log = run(cmd, 300)
                open(f"{logdir}/build-{name}-{target}.log", "w").write("$ " + " ".join(cmd) + "\n" + log)
                if rc != 0:
                    entry["error"] = f"{target}: {log[-400:]}"
                    break
                with open(out_bin, "rb") as f:
                    hdr = f.read(20)
                machine = struct.unpack_from("<H", hdr, 18)[0]
                entry[target] = {"path": os.path.relpath(out_bin, ROOT), "sha256": sha(out_bin),
                                 "elf_class": hdr[4], "e_machine": machine}
            info["builds"][name] = entry
        return info
    finally:
        shutil.rmtree(src, ignore_errors=True)


# ------------------------------------------------------------ test fixture

class Compositor(threading.Thread):
    """Runs the fake compositor in its own thread; other threads queue calls."""

    def __init__(self, path):
        super().__init__(daemon=True)
        self.srv = FakeCompositor(path, GLOBALS)
        self.calls = queue.Queue()
        self.stop_flag = False

    def run(self):
        if not self.srv.accept(10):
            return
        while not self.stop_flag:
            self.srv.pump(0.02)
            while not self.calls.empty():
                fn, box = self.calls.get()
                try:
                    box.append(fn(self.srv))
                except Exception as e:  # surfaced to the caller
                    box.append(e)

    def call(self, fn, timeout=3.0):
        box = []
        self.calls.put((fn, box))
        end = time.monotonic() + timeout
        while not box and time.monotonic() < end:
            time.sleep(0.01)
        if not box:
            raise TimeoutError("compositor call timed out")
        if isinstance(box[0], Exception):
            raise box[0]
        return box[0]


def descendants(pid):
    kids = {}
    for p in glob.glob("/proc/[0-9]*/stat"):
        try:
            s = open(p).read()
            kids.setdefault(int(s[s.rfind(")") + 2:].split()[1]), []).append(int(p.split("/")[2]))
        except (OSError, ValueError, IndexError):
            pass
    out, todo = [], [pid]
    while todo:
        for c in kids.get(todo.pop(), []):
            out.append(c)
            todo.append(c)
    return out


def alive(pid):
    try:
        st = open(f"/proc/{pid}/stat").read()
        return st[st.rfind(")") + 2] != "Z"
    except OSError:
        return False


class App:
    def __init__(self, case, binary, extra=(), control=True, max_seconds=60, pre=None):
        self.case = case
        self.dir = tempfile.mkdtemp(prefix=RUN_PREFIX)
        os.chmod(self.dir, 0o700)
        self.wl = os.path.join(self.dir, "wl")
        self.ctl = os.path.join(self.dir, "ctl")
        if pre:
            pre(self)
        self.comp = Compositor(self.wl)
        self.comp.start()
        self.out = open(os.path.join(case.logdir, "app.stdout"), "wb")
        self.err = open(os.path.join(case.logdir, "app.stderr"), "wb")
        argv = [binary, "--path", self.wl, "--max-seconds", str(max_seconds)] + list(extra)
        if control:
            argv += ["--control", self.ctl]
        env = {"PATH": "/usr/bin:/bin", "HOME": self.dir, "TZ": "UTC",
               "ASAN_OPTIONS": "detect_leaks=1:abort_on_error=0:exitcode=99", "UBSAN_OPTIONS": "halt_on_error=1"}
        self.argv = argv
        self.proc = subprocess.Popen(argv, stdout=self.out, stderr=self.err, cwd=self.dir, env=env,
                                     start_new_session=True)
        self.t = SocketTransport(self.ctl, timeout=5)
        self.shells = set()

    def wait_ready(self, timeout=10):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self.proc.poll() is not None:
                return False
            if os.path.exists(self.ctl):
                try:
                    if self.status():
                        return True
                except ControlError:
                    pass
            time.sleep(0.05)
        return False

    def req(self, op, flags=0, payload=b""):
        return self.t.request(op, flags, payload)

    def status(self):
        result, body = self.req(1)
        kv = parse_kv(body)
        if kv.get("shell_pid", "0") != "0":
            self.shells.add(int(kv["shell_pid"]))
        return kv

    def submit(self, text, flags=0):
        return self.req(2, flags, text.encode() if isinstance(text, str) else text)

    def output(self, since=0, max_bytes=0):
        result, body = self.req(3, 0, output_payload(since, max_bytes))
        return result, (parse_output(body) if result == 0 else body)

    def wait_output(self, since, predicate, timeout=8):
        end, data = time.monotonic() + timeout, b""
        while time.monotonic() < end:
            r, o = self.output(since)
            if r == 0:
                data = o["data"]
                if predicate(data.replace(b"\r", b"")):
                    return data.replace(b"\r", b"")
            time.sleep(0.05)
        return data.replace(b"\r", b"")

    def wait_status(self, key, value, timeout=5):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self.status().get(key) == value:
                return True
            time.sleep(0.05)
        return False

    def stdout(self):
        self.out.flush()
        return open(os.path.join(self.case.logdir, "app.stdout"), "rb").read().decode("utf-8", "replace")

    def stderr(self):
        self.err.flush()
        return open(os.path.join(self.case.logdir, "app.stderr"), "rb").read().decode("utf-8", "replace")

    def stop(self, sig=signal.SIGTERM, timeout=6):
        if self.proc.poll() is None:
            self.proc.send_signal(sig)
            try:
                self.proc.wait(timeout)
            except subprocess.TimeoutExpired:
                pass
        return self.proc.poll()

    def cleanup(self):
        killed = []
        if self.proc.poll() is None:
            for p in descendants(self.proc.pid) + [self.proc.pid]:
                try:
                    os.kill(p, signal.SIGKILL)
                    killed.append(p)
                except ProcessLookupError:
                    pass
            self.proc.wait(5)
        for pid in self.shells:  # shells run in their own session
            if alive(pid):
                killed.append(pid)
                try:
                    os.kill(pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
        self.comp.stop_flag = True
        self.comp.join(2)
        self.comp.srv.shutdown()
        self.out.close()
        self.err.close()
        shutil.rmtree(self.dir, ignore_errors=True)
        return killed


class Case:
    def __init__(self, name, logdir):
        self.name, self.logdir, self.checks = name, logdir, []
        os.makedirs(logdir, exist_ok=True)

    def expect(self, cond, text):
        self.checks.append((bool(cond), text))
        return bool(cond)


def stable(kv):
    return {k: v for k, v in kv.items() if k not in VOLATILE}


# -------------------------------------------------------------------- cases

def t_status_and_socket(c, b):
    a = App(c, b)
    try:
        c.expect(a.wait_ready(), "control socket answers after startup")
        st = os.lstat(a.ctl)
        c.expect(stat.S_ISSOCK(st.st_mode) and stat.S_IMODE(st.st_mode) == 0o600, f"socket mode {oct(st.st_mode)} is 0600")
        kv = a.status()
        c.expect(kv.get("version") == "1" and kv.get("panel") == "overview" and kv.get("terminal_active") == "0",
                 f"initial status overview, no terminal ({kv.get('panel')})")
        c.expect("CONTROL_SOCKET " + a.ctl in a.stdout(), "startup prints CONTROL_SOCKET")
    finally:
        a.stop()
        c.expect(not os.path.exists(a.ctl), "socket removed on SIGTERM")
        c.expect("CONTROL_SOCKET_REMOVED" in a.stdout(), "exit prints CONTROL_SOCKET_REMOVED")
        c.expect(a.proc.returncode == 0, f"exit status 0 after SIGTERM (got {a.proc.returncode})")
        a.cleanup()


def t_open_apps(c, b):
    a = App(c, b)
    try:
        a.wait_ready()
        for app_id, panel in (("files", "files"), ("network", "network"), ("system", "system"), ("console", "console"),
                              ("apps", "apps"), ("overview", "overview"), ("terminal", "terminal")):
            r, body = a.req(5, 0, app_id.encode())
            kv = a.status()
            c.expect(r == 0 and kv["panel"] == panel, f"open {app_id} -> panel {kv['panel']}")
        kv = a.status()
        c.expect(kv["terminal_active"] == "1" and kv["terminal_running"] == "1", "terminal open with a running shell")
        a.req(5, 0, b"files")
        kv = a.status()
        c.expect(kv["panel"] == "files" and kv["files_path"] == "/" and kv["terminal_active"] == "0",
                 "opening Files from an idle terminal leaves the shell (panel 1 is shared with Console)")
        before = stable(a.status())
        for bad, code in ((b"nosuch", 7), (b"not-installed", 7), (b"Files", 4), (b"files\0", 4), (b"", 4), (b"x" * 41, 4)):
            r, _ = a.req(5, 0, bad)
            c.expect(r == code, f"open {bad[:12]!r} -> result {r} (want {code})")
        c.expect(stable(a.status()) == before, "invalid app ids leave the state unchanged")
    finally:
        a.stop(); a.cleanup()


def t_submit_output(c, b):
    a = App(c, b)
    try:
        a.wait_ready()
        r, body = a.submit("echo FIRST_$((20+1))")
        kv = parse_kv(body)
        c.expect(r == 0 and kv.get("submitted") == "1", "submit opens the terminal and submits")
        c.expect(a.status()["panel"] == "terminal", "submit switched the UI to the terminal panel")
        first = a.wait_output(int(kv["output_offset"]), lambda d: b"\nFIRST_21\n" in d)
        c.expect(b"\nFIRST_21\n" in first, "output of the first command retrieved by offset")
        r, body = a.submit("echo SECOND_$((40+2))")
        off2 = int(parse_kv(body)["output_offset"])
        second = a.wait_output(off2, lambda d: b"\nSECOND_42\n" in d)
        c.expect(b"SECOND_42" in second and b"FIRST_21" not in second,
                 "output since the second submission excludes earlier output")
        c.expect(b"echo SECOND_$((40+2))" in second, "the shell's echo of the command is part of new output")
        r, o = a.output(0, 10)
        c.expect(r == 0 and len(o["data"]) == 10 and o["more"], "OUTPUT max caps the bytes and sets 'more'")
        r, body = a.req(6, 0, struct.pack("<I", 5))
        lines = body.decode().splitlines()
        c.expect(r == 0 and 1 <= len(lines) <= 5 and any("SECOND_42" in l for l in lines),
                 f"SCREEN 5 returns the last rendered lines ({len(lines)})")
    finally:
        a.stop(); a.cleanup()


def literal_command():
    return "cat <<'AUCTL_EOF'\n" + LITERAL + "\nAUCTL_EOF"


def t_literal_layers(c, b):
    a = App(c, b)
    client = b.replace("-tvui", "-ctl")
    try:
        a.wait_ready()
        cmd = literal_command()
        target = LITERAL.encode()

        def check(label, offset):
            data = a.wait_output(offset, lambda d: target in d.split(b"\n"))
            c.expect(target in data.split(b"\n"), f"{label}: literal line arrives unchanged")

        r, body = a.submit(cmd)
        check("python socket client", int(parse_kv(body)["output_offset"]))
        # Python wrapper CLI -> native client (argv, no shell)
        cmdfile = os.path.join(a.dir, "cmd.txt")
        open(cmdfile, "wb").write(cmd.encode())
        off = int(a.status()["output_offset"])
        rc, out = run([sys.executable, "-B", f"{HERE}/appctl.py", "--socket", a.ctl, "--native", client,
                       "command", "--file", cmdfile], 20)
        c.expect(rc == 0 and "submitted=1" in out, f"wrapper --native submit exit {rc}")
        check("wrapper -> native client", off)
        # TV path with the loader replaced: shlex.join'd string parsed by a real sh
        tv = appctl.TvExec("0.7-000000000000", loader="none")
        nt = appctl.NativeTransport(a.ctl, client, 5, tv)
        client_argv = nt.argv(2, 0, cmd.encode())
        remote = shlex.join(tv.remote_argv(client_argv))
        c.expect(shlex.split(remote) == client_argv, "shlex round trip of the remote command")
        off = int(a.status()["output_offset"])
        rc, out = run(["sh", "-c", remote], 20)
        c.expect(rc == 0, f"remote-style 'sh -c' invocation exit {rc}")
        check("sh -c remote string -> native client", off)
        host = tv.host_argv(client_argv, 5)
        c.expect(host[1].endswith("tv-exec.py") and host[2] == "--command" and host[3] == remote,
                 "tv-exec argv carries the remote string as one argument")
    finally:
        a.stop(); a.cleanup()


def t_busy_interrupt(c, b):
    a = App(c, b)
    try:
        a.wait_ready()
        r, body = a.submit("sleep 30")
        c.expect(r == 0, "long-running command submitted")
        c.expect(a.wait_status("foreground_busy", "1"), "status reports a busy foreground job")
        off = int(a.status()["output_offset"])
        r, body = a.submit("echo SHOULD_NOT_RUN")
        c.expect(r == 5 and b"foreground_pgid=" in body, f"second submit refused BUSY (result {r})")
        r, _ = a.req(5, 0, b"files")
        c.expect(r == 5 and a.status()["panel"] == "terminal", "opening another app while busy refused, UI unchanged")
        # UI loop stays responsive while the shell job runs
        t0 = a.status()
        lat = []
        for _ in range(10):
            s = time.monotonic(); a.status(); lat.append(time.monotonic() - s)
        serial = a.comp.call(lambda srv: srv.ping_message())
        a.comp.call(lambda srv: srv.send_raw(serial[1]))
        pong = False
        end = time.monotonic() + 2
        while time.monotonic() < end and not pong:
            pong = a.comp.call(lambda srv: (srv.wm_base, serial[0]) in srv.pongs)
            time.sleep(0.05)
        t1 = a.status()
        c.expect(max(lat) < 0.5, f"status latency during busy job max {max(lat)*1000:.0f} ms")
        c.expect(pong, "compositor ping answered while the job runs")
        c.expect(int(t1["loop_ticks"]) > int(t0["loop_ticks"]), "main loop keeps ticking")
        r, body = a.req(4)
        kv = parse_kv(body)
        c.expect(r == 0 and kv.get("foreground_busy_before") == "1", "interrupt sent to the busy job")
        c.expect(a.wait_status("foreground_busy", "0", 3), "foreground idle after ^C")
        r, body = a.submit("echo AFTER_$((1+1))")
        data = a.wait_output(int(parse_kv(body)["output_offset"]), lambda d: b"\nAFTER_2\n" in d)
        c.expect(b"\nAFTER_2\n" in data, "next command runs after the interrupt")
        c.expect(b"SHOULD_NOT_RUN\n" not in a.output(off)[1]["data"].replace(b"\r", b"").replace(b"echo SHOULD", b""),
                 "the refused command never reached the shell")
        # FORCE writes into a foreground program on purpose
        r, _ = a.submit("cat")
        a.wait_status("foreground_busy", "1")
        r, body = a.submit("typed-into-cat", flags=appctl.F_FORCE)
        kv = parse_kv(body)
        data = a.wait_output(int(kv["output_offset"]), lambda d: d.count(b"typed-into-cat") >= 2)
        c.expect(r == 0 and kv.get("forced") == "1" and data.count(b"typed-into-cat") >= 2,
                 "FORCE submits into the foreground program (echoed and printed by cat)")
        a.req(4)
        c.expect(a.wait_status("foreground_busy", "0", 3), "cat interrupted")
    finally:
        a.stop(); a.cleanup()


def raw_exchange(path, data, read_timeout=3):
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(read_timeout)
    s.connect(path)
    s.sendall(data)
    hdr = b""
    try:
        while len(hdr) < 16:
            chunk = s.recv(16 - len(hdr))
            if not chunk:
                break
            hdr += chunk
    except socket.timeout:
        pass
    return s, hdr


def t_malformed(c, b):
    a = App(c, b)
    try:
        a.wait_ready()
        a.submit("echo READY")
        a.wait_output(0, lambda d: b"\nREADY\n" in d)
        time.sleep(0.3)
        before = stable(a.status())
        s, hdr = raw_exchange(a.ctl, b"XXXX" + b"\0" * 12)
        closed = s.recv(1) == b""
        c.expect(hdr[:4] == b"AUR1" and struct.unpack_from("<I", hdr, 4)[0] == 1 and closed,
                 "bad magic -> BAD_MAGIC then close")
        s.close()
        s, hdr = raw_exchange(a.ctl, b"AUC1" + struct.pack("<III", 2, 0, 5000))
        closed = s.recv(1) == b""
        c.expect(struct.unpack_from("<I", hdr, 4)[0] == 3 and closed, "length 5000 -> TOO_LARGE then close")
        s.close()
        s, hdr = raw_exchange(a.ctl, frame(99))
        c.expect(struct.unpack_from("<I", hdr, 4)[0] == 2, "unknown op -> BAD_OP")
        s.sendall(frame(1))
        h2 = s.recv(16)
        c.expect(struct.unpack_from("<I", h2, 4)[0] == 0 if len(h2) == 16 else False,
                 "connection stays usable after BAD_OP")
        s.close()
        for label, op, payload, want in (("NUL in command", 2, b"echo a\0b", 4), ("empty command", 2, b"", 4),
                                         ("2049-byte command", 2, b"x" * 2049, 4), ("OUTPUT short payload", 3, b"1234", 4),
                                         ("OUTPUT beyond end", 3, output_payload(1 << 40), 4),
                                         ("STATUS with payload", 1, b"x", 4), ("SCREEN 401 lines", 6, struct.pack("<I", 1000), 4)):
            r, body = a.req(op, 0, payload)
            c.expect(r == want, f"{label} -> result {r} (want {want}) {body[:30]!r}")
        after = stable(a.status())
        c.expect(after == before, "malformed requests changed no state (panel, terminal, output offset)")
    finally:
        a.stop(); a.cleanup()


def t_partial_io(c, b):
    a = App(c, b)
    try:
        a.wait_ready()
        s = socket.socket(socket.AF_UNIX)
        s.settimeout(5)
        s.connect(a.ctl)
        for byte in frame(1):
            s.sendall(bytes([byte]))
            time.sleep(0.02)
        hdr = recv_n(s, 16)
        body = recv_n(s, struct.unpack_from("<I", hdr, 12)[0])
        s.close()
        c.expect(struct.unpack_from("<I", hdr, 4)[0] == 0 and b"version=1" in body, "request sent one byte at a time")
        r, body = a.submit("head -c 70000 /dev/zero | tr '\\000' x; echo; echo FLOOD_DONE")
        start = int(parse_kv(body)["output_offset"])
        t_flood = time.monotonic()
        while time.monotonic() - t_flood < 15:   # follow the stream; the ring keeps only 64 KiB
            r, o = a.output(start)
            if b"\nFLOOD_DONE" in o["data"].replace(b"\r", b""):
                break
            start = max(start, o["end"] - 16)
            time.sleep(0.05)
        c.expect(time.monotonic() - t_flood < 15, f"flood finished in {time.monotonic() - t_flood:.1f} s")
        kv = a.status()
        c.expect(int(kv["output_offset"]) > 65536 and int(kv["output_oldest"]) > 0, "ring wrapped past 64 KiB")
        s = socket.socket(socket.AF_UNIX)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        s.settimeout(10)
        s.connect(a.ctl)
        s.sendall(frame(3, 0, output_payload(0, 0)))
        got = b""
        need = None
        while need is None or len(got) < need:
            chunk = s.recv(1000)
            if not chunk:
                break
            got += chunk
            if need is None and len(got) >= 16:
                need = 16 + struct.unpack_from("<I", got, 12)[0]
            time.sleep(0.002)
        s.close()
        o = parse_output(got[16:])
        c.expect(len(got) == need and o["lost"] and len(o["data"]) == 65536 - 24,
                 f"64 KiB reply read slowly in 1000-byte pieces ({len(got)} bytes, lost={o['lost']})")
        c.expect(a.status()["panel"] == "terminal", "app healthy after the slow reader")
    finally:
        a.stop(); a.cleanup()


def recv_n(s, n):
    b = b""
    while len(b) < n:
        chunk = s.recv(n - len(b))
        if not chunk:
            break
        b += chunk
    return b


def t_deadlines_limits(c, b):
    a = App(c, b)
    try:
        a.wait_ready()
        pid = a.proc.pid
        fds0 = len(os.listdir(f"/proc/{pid}/fd"))
        idle = socket.socket(socket.AF_UNIX); idle.connect(a.ctl)
        half = socket.socket(socket.AF_UNIX); half.connect(a.ctl); half.sendall(b"AUC1\x01\0")
        t0 = time.monotonic()
        r, _ = a.req(1)
        c.expect(r == 0, "another client served while two clients stall")
        idle.settimeout(9); half.settimeout(9)
        e1 = idle.recv(1) == b""; t1 = time.monotonic() - t0
        e2 = half.recv(1) == b""
        c.expect(e1 and e2 and 4 <= t1 <= 8, f"idle and half-request clients closed by the 5 s deadline ({t1:.1f} s)")
        idle.close(); half.close()
        held = []
        for _ in range(4):
            s = socket.socket(socket.AF_UNIX); s.connect(a.ctl); held.append(s)
        time.sleep(0.4)
        extra = socket.socket(socket.AF_UNIX); extra.settimeout(3); extra.connect(a.ctl)
        hdr = recv_n(extra, 16)
        c.expect(len(hdr) == 16 and struct.unpack_from("<I", hdr, 4)[0] == 10, "5th concurrent client gets SERVER_FULL")
        extra.close()
        for s in held:
            s.close()
        time.sleep(0.4)
        ok = 0
        for _ in range(200):
            r, _ = a.req(1)
            ok += r == 0
        c.expect(ok == 200, f"200 sequential connections answered ({ok})")
        time.sleep(0.4)
        fds1 = len(os.listdir(f"/proc/{pid}/fd"))
        c.expect(fds1 == fds0, f"app fd count unchanged ({fds0} -> {fds1})")
    finally:
        a.stop(); a.cleanup()


def t_inheritance_and_lifecycle(c, b):
    a = App(c, b)
    try:
        a.wait_ready()
        r, body = a.submit("ls -l /proc/$$/fd; echo FD_DONE")
        data = a.wait_output(int(parse_kv(body)["output_offset"]), lambda d: b"\nFD_DONE\n" in d)
        listing = [l for l in data.split(b"\n") if b"->" in l]
        sockets = [l for l in listing if b"socket:" in l]
        c.expect(listing and not sockets, f"shell sees no inherited sockets ({len(listing)} fds, {len(sockets)} sockets)")
        shell1 = int(a.status()["shell_pid"])
        a.submit("exit")
        c.expect(a.wait_status("terminal_running", "0", 5), "shell exit detected")
        r, body = a.submit("echo NOPE")
        c.expect(r == 6 and b"shell_exited" in body, "submit after exit -> NO_TERMINAL without --restart")
        r, body = a.submit("echo RESTARTED_$((3*3))", flags=appctl.F_RESTART)
        data = a.wait_output(int(parse_kv(body)["output_offset"]), lambda d: b"\nRESTARTED_9\n" in d)
        shell2 = int(a.status()["shell_pid"])
        c.expect(r == 0 and b"RESTARTED_9" in data and shell2 != shell1, "--restart starts a new shell and runs the command")
        c.expect(not alive(shell1), "old shell gone")
        a.submit("sleep 300 &")
        time.sleep(0.5)
        r, _ = a.req(5, 0, b"system")
        c.expect(r == 0 and a.status()["panel"] == "system", "open system leaves the idle terminal")
        c.expect(not alive(shell2), "shell ended when leaving the terminal")
        st = a.stop()
        c.expect(st == 0 and not os.path.exists(a.ctl), "clean exit removes the socket")
        left = [p for p in descendants(1) if p in a.shells and alive(p)]
        c.expect(not left, "no shells left after exit")
    finally:
        a.stop(); a.cleanup()


def t_collisions(c, b):
    # Existing regular file at the path
    def mkfile(app):
        open(app.ctl, "w").write("keep me\n")
    a = App(c, b, pre=mkfile)
    try:
        rc = a.proc.wait(10)
        c.expect(rc == 2 and "refusing to use" in a.stderr(), f"existing file -> exit {rc} with a clear message")
        c.expect(open(a.ctl).read() == "keep me\n", "existing file untouched")
    finally:
        a.cleanup()

    def mklink(app):
        os.symlink("/nonexistent-target", app.ctl)
    a = App(c, b, pre=mklink)
    try:
        rc = a.proc.wait(10)
        c.expect(rc == 2 and os.readlink(a.ctl) == "/nonexistent-target", "dangling symlink at path refused and kept")
    finally:
        a.cleanup()

    def open_dir(app):
        os.chmod(app.dir, 0o777)
    a = App(c, b, pre=open_dir)
    try:
        rc = a.proc.wait(10)
        c.expect(rc == 2 and "group/other write" in a.stderr(), "world-writable control directory refused")
    finally:
        os.chmod(a.dir, 0o700)
        a.cleanup()

    # Path replaced by another file while running: left alone on exit
    a = App(c, b)
    try:
        a.wait_ready()
        os.unlink(a.ctl)
        open(a.ctl, "w").write("someone else\n")
        a.stop()
        c.expect("CONTROL_SOCKET_LEFT" in a.stdout() and open(a.ctl).read() == "someone else\n",
                 "a replaced path is not removed at exit")
    finally:
        a.cleanup()

    # Without --control no socket appears
    a = App(c, b, control=False)
    try:
        time.sleep(1.5)
        c.expect(a.proc.poll() is None and not os.path.exists(a.ctl) and "CONTROL_SOCKET" not in a.stdout(),
                 "control socket stays disabled by default")
    finally:
        a.stop(); a.cleanup()


def t_browser_and_client(c, b):
    client = b.replace("-tvui", "-ctl")
    a = App(c, b)
    try:
        a.wait_ready()
        if os.path.exists("/usr/bin/app_launcher"):
            c.expect(True, "SKIP browser failure path: launcher exists on host")
        else:
            r, _ = a.req(5, 0, b"browser")
            c.expect(r == 0, "open browser accepted (launcher missing on host)")
            end = time.monotonic() + 4
            while time.monotonic() < end and "failed" not in a.status().get("notice", ""):
                time.sleep(0.05)
            kv = a.status()
            c.expect("Browser launch failed" in kv["notice"] and kv["browser_launching"] == "0" and a.proc.poll() is None,
                     "launch failure reported, UI keeps running")
        rc, out = run([client, "--socket", a.ctl, "--status"], 10)
        c.expect(rc == 0 and "version=1" in out, "native --status exit 0")
        rc, out = run([client, "--socket", a.ctl, "--app", "nosuch"], 10)
        c.expect(rc == 17 and "UNKNOWN_APP" in out, f"native --app nosuch exit {rc}")
        rc, out = run([client, "--socket", a.ctl, "--command-hex", "6563686f"], 10)
        c.expect(rc == 0 and "submitted=1" in out, "native --command-hex submit")
        rc, out = run([client, "--socket", a.ctl, "--command-hex", "6x"], 10)
        c.expect(rc == 2, "invalid hex -> usage exit 2")
        rc, out = run([client, "--socket", a.ctl + ".missing", "--status"], 10)
        c.expect(rc == 3, f"missing socket -> exit 3 (got {rc})")
        silent = socket.socket(socket.AF_UNIX)
        spath = os.path.join(a.dir, "silent")
        silent.bind(spath); silent.listen(1)
        t0 = time.monotonic()
        rc, out = run([client, "--socket", spath, "--status", "--timeout", "1"], 10)
        el = time.monotonic() - t0
        silent.close()
        c.expect(rc == 4 and el < 3, f"server that never replies -> exit 4 after {el:.1f} s")
        rc, out = run([client, "--status"], 10)
        c.expect(rc == 2, "missing --socket -> usage exit 2")
        rc, out = run([sys.executable, "-B", f"{HERE}/appctl.py", "--socket", "/x", "--tv", "--release",
                       "0.7-29ec8e91f9d8", "--dry-run", "command", LITERAL], 20)
        c.expect(rc == 0 and LITERAL.encode().hex() in out and "elf-run.dll" in out,
                 "wrapper --tv --dry-run prints the hex-encoded remote command and runs nothing")
        rc, out = run([sys.executable, "-B", f"{HERE}/appctl.py", "--socket", a.ctl, "run",
                       "echo RUN_$((5+5)); sleep 0.2"], 30)
        c.expect(rc == 0 and "RUN_10" in out and "state=settled" in out and "no exit status" in out,
                 "wrapper run streams output and reports 'settled', not an exit status")
    finally:
        a.stop(); a.cleanup()


def t_remote_enter_busy(c, b):
    """Remote Enter must not type the preset command into a running foreground program."""
    a = App(c, b)
    try:
        a.wait_ready()
        r, _ = a.req(5, 0, b"terminal")
        kv = a.status()
        c.expect(r == 0 and kv["remote_mode"] == "1", f"terminal in remote mode, preset {kv['remote_preset']!r}")
        preset = kv["remote_preset"].encode()
        r, body = a.submit("cat")
        c.expect(a.wait_status("foreground_busy", "1"), "cat running in the foreground")
        off = int(a.status()["output_offset"])
        a.comp.call(lambda srv: srv.key(28, 1))   # remote Enter press
        a.comp.call(lambda srv: srv.key(28, 0))
        time.sleep(0.6)
        r, o = a.output(off)
        data = o["data"].replace(b"\r", b"")
        c.expect(preset not in data, f"remote Enter did not inject {preset!r} into cat (got {data[:60]!r})")
        a.req(4)
        c.expect(a.wait_status("foreground_busy", "0", 3), "cat interrupted")
        off = int(a.status()["output_offset"])
        a.comp.call(lambda srv: srv.key(28, 1))
        a.comp.call(lambda srv: srv.key(28, 0))
        data = a.wait_output(off, lambda d: preset in d, timeout=5)
        c.expect(preset in data, "with the shell idle, remote Enter still runs the preset")
    finally:
        a.stop(); a.cleanup()


CASES = [
    ("status-and-socket", t_status_and_socket),
    ("open-apps", t_open_apps),
    ("submit-output", t_submit_output),
    ("literal-layers", t_literal_layers),
    ("busy-interrupt-responsive", t_busy_interrupt),
    ("malformed-frames", t_malformed),
    ("partial-io", t_partial_io),
    ("deadlines-limits-repeat", t_deadlines_limits),
    ("inheritance-lifecycle", t_inheritance_and_lifecycle),
    ("collisions-cleanup", t_collisions),
    ("browser-and-client", t_browser_and_client),
    ("remote-enter-while-busy", t_remote_enter_busy),
]


def main():
    if os.name == "nt":
        return subprocess.call(["wsl.exe", "-d", "archlinux", "--", "python3",
                                "/mnt/c/AU8000/tools/app-control/test_appctl.py"] + sys.argv[1:])
    args, which, only = sys.argv[1:], "all", []
    while args:
        a = args.pop(0)
        if a == "--build" and args:
            which = args.pop(0)
        elif a == "--tools" and args:
            global TOOLS
            TOOLS = os.path.abspath(args.pop(0))
        elif a == "--case" and args:
            only.append(args.pop(0))
        elif a == "--mutants":
            which = "mutants"
        elif a == "--list":
            for n, _ in CASES:
                print(n)
            return 0
        else:
            print(__doc__)
            return 4
    if which == "mutants":
        return run_mutants()
    if which not in ("zig", "asan", "all") or any(o not in dict(CASES) for o in only):
        print(__doc__)
        return 4
    run_id = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()) + f"-{os.getpid()}"
    outroot = f"{OUTROOT}/{run_id}"
    os.makedirs(outroot, exist_ok=True)
    summary = {"run_id": run_id, "tools": TOOLS, "live_source_sha256": {s: sha(f"{TOOLS}/{s}") for s in SOURCES},
               "module_sha256": {s: sha(f"{HERE}/{s}") for s in OWN}, "patch_sha256": sha(PATCH)}
    info = build_all(outroot, which)
    summary.update(info)
    worst = 0
    if "error" in info or any("error" in v for v in info["builds"].values()):
        print("BUILD FAILED", json.dumps(info, indent=1)[:2000])
        worst = 2
    else:
        for name, v in info["builds"].items():
            print("BUILD", name, {k: (x.get("sha256", "")[:12], x.get("e_machine")) for k, x in v.items()
                                  if isinstance(x, dict)} if "unavailable" not in v else v)
    summary["cases"] = []
    tmp_before = set(glob.glob(f"/tmp/{RUN_PREFIX}*"))
    for build in ("zig", "asan"):
        if worst or (which != "all" and which != build) or "tvui" not in info["builds"].get(build, {}):
            continue
        binary = f"{ROOT}/" + info["builds"][build]["tvui"]["path"]
        for name, fn in CASES:
            if only and name not in only:
                continue
            c = Case(name, f"{outroot}/{build}/{name}")
            t0 = time.monotonic()
            try:
                fn(c, binary)
            except Exception as e:
                c.expect(False, f"harness exception {type(e).__name__}: {e}")
            errs = ""
            for log in glob.glob(f"{c.logdir}/app.stderr"):
                errs = open(log, errors="replace").read()
            if "AddressSanitizer" in errs or "runtime error" in errs or "LeakSanitizer" in errs:
                c.expect(False, "sanitizer report in app.stderr")
            ok = all(x for x, _ in c.checks)
            worst = max(worst, 0 if ok else 1)
            summary["cases"].append({"build": build, "case": name, "pass": ok, "seconds": round(time.monotonic() - t0, 1),
                                     "checks": [{"ok": x, "text": t} for x, t in c.checks]})
            print(f"{'PASS' if ok else 'FAIL'} {build:5} {name:28} {time.monotonic() - t0:5.1f}s "
                  f"{sum(x for x, _ in c.checks)}/{len(c.checks)}")
            for x, t in c.checks:
                if not x:
                    print("      -", t)
    left_tmp = sorted(set(glob.glob(f"/tmp/{RUN_PREFIX}*")) - tmp_before)
    bins = {f"{ROOT}/" + v["tvui"]["path"] for v in info["builds"].values() if isinstance(v.get("tvui"), dict)}
    left_proc = []
    for p in glob.glob("/proc/[0-9]*/exe"):
        try:
            if os.readlink(p) in bins:
                left_proc.append(p.split("/")[2])
        except OSError:
            pass
    summary["cleanup"] = {"tmp_dirs_left": left_tmp, "app_processes_left": left_proc}
    if left_tmp or left_proc:
        worst = max(worst, 1)
    summary["exit"] = worst
    for path in (f"{outroot}/summary.json", f"{OUTROOT}/latest.json"):
        json.dump(summary, open(path, "w"), indent=2)
    n = len(summary["cases"])
    print(f"CLEANUP tmp_dirs_left={len(left_tmp)} app_processes_left={len(left_proc)}")
    print(f"RESULT exit={worst} cases={n} pass={sum(c['pass'] for c in summary['cases'])} "
          f"logs={os.path.relpath(outroot, ROOT)}")
    return worst


def run_mutants():
    run_id = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()) + f"-{os.getpid()}"
    outroot = f"{OUTROOT}/{run_id}-mutants"
    os.makedirs(outroot, exist_ok=True)
    results, worst = [], 0
    for name, (_rel, _old, _new, target) in MUTANTS.items():
        info = build_all(outroot, "zig", mutant=name)
        if "error" in info or "error" in info["builds"].get("zig", {}):
            results.append({"mutant": name, "result": "build-or-pattern-failed", "info": str(info)[:300]})
            worst = 1
            print(f"MUTANT {name:16} ERROR {info.get('error') or info['builds']['zig'].get('error')}")
            continue
        c = Case(target, f"{outroot}/{name}/{target}")
        try:
            dict(CASES)[target](c, f"{ROOT}/" + info["builds"]["zig"]["tvui"]["path"])
        except Exception as e:
            c.expect(False, f"harness exception {e}")
        failed = [t for x, t in c.checks if not x]
        killed = bool(failed)
        worst = max(worst, 0 if killed else 1)
        results.append({"mutant": name, "target": target, "result": "killed" if killed else "survived",
                        "failed_checks": failed[:5]})
        print(f"MUTANT {name:16} {'KILLED' if killed else 'SURVIVED'} by {target}: {failed[0] if failed else ''}")
    json.dump({"mutants": results, "exit": worst}, open(f"{outroot}/summary.json", "w"), indent=2)
    print(f"RESULT exit={worst} logs={os.path.relpath(outroot, ROOT)}")
    return worst


if __name__ == "__main__":
    sys.exit(main())
