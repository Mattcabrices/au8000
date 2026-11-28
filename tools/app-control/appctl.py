#!/usr/bin/env python3
"""PC-side wrapper for the AU8000 UI control socket (protocol AUC1).

Transports
  --socket PATH                 talk to a local Unix socket directly (Linux/WSL host tests)
  --native CLIENT --socket PATH run a local au8000-ctl binary (exercises the native client)
  --tv --socket PATH            run au8000-ctl on the TV through tools/tv-exec.py and the
                                installed release's elf-run loader (prepared; needs the device)

Verbs
  status | command TEXT | command --file F | output [--since N] [--max N] | screen [N]
  | interrupt | app ID | run TEXT [--settle-ms N] [--wait S]

Command text is data end to end: it is hex-encoded before it leaves this
program, passed as one argv element (never through a local shell), and the
remote command string is built with shlex.join, so quotes, $, backticks,
spaces and newlines arrive unchanged. `run` reports what was observed
(output since submission, whether the foreground went idle); it never
invents an exit status.

Exit status mirrors au8000-ctl: 0 OK, 2 usage, 3 connect, 4 timeout,
5 protocol, 10+N server result N (e.g. 15 BUSY, 17 UNKNOWN_APP).
"""
import argparse
import os
import re
import shlex
import socket
import struct
import subprocess
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
OPS = {"status": 1, "command": 2, "output": 3, "interrupt": 4, "app": 5, "screen": 6}
RESULTS = ["OK", "BAD_MAGIC", "BAD_OP", "TOO_LARGE", "BAD_PAYLOAD", "BUSY", "NO_TERMINAL", "UNKNOWN_APP",
           "WRITE_FAILED", "DENIED", "SERVER_FULL", "INTERNAL"]
F_FORCE, F_NO_CLEAR, F_RESTART = 1, 2, 4
MAX_REQUEST, MAX_REPLY = 4096, 65536
RELEASE_RE = re.compile(r"0[.][0-9]+-[0-9a-f]{12}")


class ControlError(Exception):
    def __init__(self, code, message):
        super().__init__(message)
        self.code = code


def frame(op, flags=0, payload=b""):
    if len(payload) > MAX_REQUEST:
        raise ControlError(2, f"payload {len(payload)} > {MAX_REQUEST} bytes")
    return b"AUC1" + struct.pack("<III", op, flags, len(payload)) + payload


def output_payload(since=0, max_bytes=0):
    return struct.pack("<QI", since, max_bytes)


def parse_kv(data):
    out = {}
    for line in data.decode("ascii", "replace").splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out[k] = v
    return out


def parse_output(body):
    if len(body) < 24:
        raise ControlError(5, "short OUTPUT reply")
    start, end, flags, _ = struct.unpack_from("<QQII", body)
    return {"start": start, "end": end, "lost": bool(flags & 1), "more": bool(flags & 2), "data": body[24:]}


class SocketTransport:
    """Direct protocol client (Python), used on Linux hosts and by the tests."""

    def __init__(self, path, timeout=5.0):
        self.path, self.timeout = path, timeout

    def request(self, op, flags=0, payload=b""):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(self.timeout)
        try:
            try:
                s.connect(self.path)
            except OSError as e:
                raise ControlError(3, f"connect {self.path}: {e}")
            s.sendall(frame(op, flags, payload))
            hdr = recv_exact(s, 16)
            if hdr[:4] != b"AUR1":
                raise ControlError(5, "bad reply magic")
            result, rop, length = struct.unpack_from("<III", hdr, 4)
            if length > MAX_REPLY:
                raise ControlError(5, "reply too large")
            return result, recv_exact(s, length)
        except socket.timeout:
            raise ControlError(4, "timed out")
        finally:
            s.close()


def recv_exact(s, n):
    buf = b""
    while len(buf) < n:
        chunk = s.recv(n - len(buf))
        if not chunk:
            raise ControlError(5, "connection closed")
        buf += chunk
    return buf


class NativeTransport:
    """Runs au8000-ctl (locally, or remotely through tv-exec) for each request."""

    def __init__(self, socket_path, client, timeout=5, tv=None):
        self.socket_path, self.client, self.timeout, self.tv = socket_path, client, timeout, tv

    def argv(self, op, flags=0, payload=b"", since=0, max_bytes=0, lines=0):
        a = [self.client, "--socket", self.socket_path, "--timeout", str(self.timeout)]
        if op == 1:
            a.append("--status")
        elif op == 2:
            a += ["--command-hex", payload.hex()]
        elif op == 3:
            a += ["--output", "--since", str(since), "--max", str(max_bytes)]
        elif op == 4:
            a.append("--interrupt")
        elif op == 5:
            a += ["--app", payload.decode("ascii")]
        elif op == 6:
            a += ["--screen"] + ([str(lines)] if lines else [])
        if flags & F_FORCE:
            a.append("--force")
        if flags & F_NO_CLEAR:
            a.append("--no-clear")
        if flags & F_RESTART:
            a.append("--restart")
        return a

    def run(self, argv):
        if self.tv:
            return self.tv.run(argv, self.timeout)
        p = subprocess.run(argv, capture_output=True, timeout=self.timeout + 5)
        return p.returncode, p.stdout, p.stderr


class TvExec:
    """Builds the remote command for tools/tv-exec.py; executes only without --dry-run."""

    def __init__(self, release, loader="elf-run", dry_run=False):
        self.release, self.loader, self.dry_run = release, loader, dry_run
        self.base = "/opt/usr/local/au8000/releases/" + release

    def remote_argv(self, client_argv):
        if self.loader == "none":
            return list(client_argv)
        return ["env", "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1", "/usr/bin/dotnet",
                self.base + "/runtime/elf-run.dll"] + list(client_argv)

    def host_argv(self, client_argv, timeout):
        remote = shlex.join(self.remote_argv(client_argv))
        return [sys.executable, os.path.join(ROOT, "tools", "tv-exec.py"), "--command", remote,
                "--label", "app-control", "--command-timeout", str(min(300, timeout + 30))]

    def run(self, client_argv, timeout):
        argv = self.host_argv(client_argv, timeout)
        if self.dry_run:
            sys.stdout.write("DRY-RUN host argv:\n")
            for a in argv:
                sys.stdout.write("  " + repr(a) + "\n")
            sys.stdout.write("DRY-RUN remote command (parsed by the TV's sh):\n  " + argv[3] + "\n")
            return 0, b"", b""
        p = subprocess.run(argv, capture_output=True, timeout=timeout + 60)
        return p.returncode, p.stdout, p.stderr


def default_release():
    for name in ("userspace-installed-release.txt", "userspace-release.txt"):
        path = os.path.join(ROOT, "local", "build", name)
        if os.path.exists(path):
            with open(path) as f:
                return f.read().strip()
    return None


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--socket", required=True, help="control socket path (on the host or the TV)")
    g = p.add_mutually_exclusive_group()
    g.add_argument("--native", metavar="CLIENT", help="local au8000-ctl binary")
    g.add_argument("--tv", action="store_true", help="run au8000-ctl on the TV via tools/tv-exec.py")
    p.add_argument("--release", help="installed release id (default: local/build/userspace-installed-release.txt)")
    p.add_argument("--client-path", help="client path on the TV (default: <release>/bin/au8000-ctl)")
    p.add_argument("--loader", choices=("elf-run", "none"), default="elf-run")
    p.add_argument("--dry-run", action="store_true", help="--tv: print the exact commands, run nothing")
    p.add_argument("--timeout", type=int, default=5)
    p.add_argument("--force", action="store_true")
    p.add_argument("--no-clear", action="store_true")
    p.add_argument("--restart", action="store_true")
    sub = p.add_subparsers(dest="verb", required=True)
    sub.add_parser("status")
    c = sub.add_parser("command")
    c.add_argument("text", nargs="?")
    c.add_argument("--file", help="read the command bytes from a file (keeps newlines exactly)")
    o = sub.add_parser("output")
    o.add_argument("--since", type=int, default=0)
    o.add_argument("--max", type=int, default=0)
    s = sub.add_parser("screen")
    s.add_argument("lines", type=int, nargs="?", default=0)
    sub.add_parser("interrupt")
    a = sub.add_parser("app")
    a.add_argument("id")
    r = sub.add_parser("run")
    r.add_argument("text", nargs="?")
    r.add_argument("--file")
    r.add_argument("--settle-ms", type=int, default=400)
    r.add_argument("--wait", type=float, default=10.0)
    args = p.parse_args(argv)
    if not 1 <= args.timeout <= 60:
        p.error("--timeout must be 1..60")
    flags = (F_FORCE if args.force else 0) | (F_NO_CLEAR if args.no_clear else 0) | (F_RESTART if args.restart else 0)

    text = None
    if args.verb in ("command", "run"):
        if (args.text is None) == (args.file is None):
            p.error("give the command TEXT or --file, not both")
        if args.file:
            with open(args.file, "rb") as f:
                text = f.read()
        else:
            text = args.text.encode("utf-8", "surrogateescape")
        if b"\0" in text or not text or len(text) > 2048:
            p.error("command must be 1..2048 bytes without NUL")

    if args.tv or args.native:
        tv = None
        if args.tv:
            release = args.release or default_release()
            if not release or not RELEASE_RE.fullmatch(release):
                p.error("unknown or malformed release id; pass --release")
            tv = TvExec(release, args.loader, args.dry_run)
            client = args.client_path or tv.base + "/bin/au8000-ctl"
        else:
            client = args.native
        nt = NativeTransport(args.socket, client, args.timeout, tv)
        if args.verb == "run":
            p.error("run is implemented for --socket and --native only; use command + output with --tv")
        op = OPS[args.verb]
        payload = text if op == 2 else args.id.encode() if op == 5 else b""
        rc, out, err = nt.run(nt.argv(op, flags, payload, getattr(args, "since", 0), getattr(args, "max", 0),
                                      getattr(args, "lines", 0)))
        sys.stdout.buffer.write(out)
        sys.stderr.buffer.write(err)
        return rc

    t = SocketTransport(args.socket, args.timeout)
    try:
        if args.verb == "run":
            return run_and_watch(t, text, flags, args.settle_ms, args.wait)
        op = OPS[args.verb]
        payload = text if op == 2 else args.id.encode() if op == 5 else \
            output_payload(args.since, args.max) if op == 3 else \
            (struct.pack("<I", args.lines) if op == 6 and args.lines else b"")
        result, body = t.request(op, flags, payload)
    except ControlError as e:
        print(f"error: {e}", file=sys.stderr)
        return e.code
    name = RESULTS[result] if result < len(RESULTS) else "UNKNOWN"
    print(f"AUCTL result={name}", file=sys.stderr)
    if op == 3 and result == 0:
        o = parse_output(body)
        print(f"AUCTL_OUTPUT start={o['start']} end={o['end']} lost={int(o['lost'])} more={int(o['more'])}",
              file=sys.stderr)
        sys.stdout.buffer.write(o["data"])
    else:
        sys.stdout.buffer.write(body)
    return 0 if result == 0 else 10 + result


def run_and_watch(t, text, flags, settle_ms, wait):
    """Submit, then stream output until the foreground is idle and quiet for settle_ms."""
    result, body = t.request(2, flags, text)
    if result:
        print(f"AUCTL result={RESULTS[result]} {body.decode('ascii', 'replace').strip()}", file=sys.stderr)
        return 10 + result
    offset = int(parse_kv(body)["output_offset"])
    deadline, quiet_since, state = time.monotonic() + wait, time.monotonic(), "timeout"
    while time.monotonic() < deadline:
        result, body = t.request(3, 0, output_payload(offset, 0))
        o = parse_output(body)
        if o["data"]:
            sys.stdout.buffer.write(o["data"])
            sys.stdout.flush()
            offset, quiet_since = o["end"], time.monotonic()
        busy = parse_kv(t.request(1)[1]).get("foreground_busy") == "1"
        if not busy and (time.monotonic() - quiet_since) * 1000 >= settle_ms:
            state = "settled"
            break
        time.sleep(0.05)
    print(f"\nAUCTL_RUN state={state} output_end={offset} (no exit status is inferred)", file=sys.stderr)
    return 0 if state == "settled" else 4


if __name__ == "__main__":
    sys.exit(main())
