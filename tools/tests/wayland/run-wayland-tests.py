#!/usr/bin/env python3
"""Wayland protocol regression tests for the real AU8000 client.

Builds tools/tvui-prototype.c (or a private copy) with zig for
x86_64-linux-musl, then runs it against wlfake.FakeCompositor on a private
Unix socket in a fresh /tmp/au8000-wl-* directory per case. Runs inside Arch
WSL; re-launches itself through wsl.exe when started on Windows.

Usage: run-wayland-tests.py [--case NAME]... [--source DIR] [--mutants] [--strict] [--list]
  --source DIR  build the client from another copy of the UI sources
  --mutants     also build intentionally broken copies and require each to be
                caught by at least one of its target cases
  --strict      cases tied to a known open defect also fail the run

Exit: 0 pass; 1 a case failed or a mutant survived; 2 build failed;
      4 bad arguments or environment.
Logs: local/wayland-tests/<UTC timestamp>/ and local/wayland-tests/latest.json
"""
import glob
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True  # keep tools/ free of __pycache__
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wlfake  # noqa: E402
from wlfake import FakeCompositor, msg, u32, wstr  # noqa: E402

ROOT = "/mnt/c/AU8000"
ZIG = f"{ROOT}/local/toolchains/zig-0.17.1/zig"
CFLAGS = ["-target", "x86_64-linux-musl", "-static", "-O1", "-Wall", "-UNDEBUG"]
SOURCES = ["tvui-prototype.c", "tvui-overview.h", "tvui-apps.h", "tvui-terminal.h", "font8x8_basic.h"]
OUTROOT = f"{ROOT}/local/wayland-tests"
BUILD_TIMEOUT = 300
CLIENT_MAX_SECONDS = os.environ.get("AU8000_WL_CLIENT_SECONDS", "8")  # override only to test the kill path
CASE_TIMEOUT = 15.0

XDG = ("xdg_wm_base", 1)
SHELL = ("wl_shell", 1)
COMP = ("wl_compositor", 4)
SHM = ("wl_shm", 1)
SEAT = ("wl_seat", 5)
POLICY = ("tizen_policy", 7)
ESC, RIGHT = 1, 106

# Cases whose failure is a reported, still-open runtime defect
# (userspace/wayland-test-fixes.patch). They are reported as KNOWN.
KNOWN = {
    "bind-versions": "D2 binds wl_compositor/wl_seat v4 regardless of the advertised version",
    "policy-old-version": "D2 binds tizen_policy v7 when an older version is advertised",
    "clean-close-after-map": "D1 EOF treated as 'no events': idle client never notices the compositor left",
    "malformed-unaligned-length": "D3 event sizes that are not multiples of 4 are accepted",
    "truncated-xdg-ping": "D3 truncated known events are skipped instead of failing",
    "truncated-legacy-ping": "D3 truncated wl_shell ping answered with a garbage serial",
}


class Case:
    def __init__(self, name, binary, outdir):
        self.name, self.binary, self.outdir = name, binary, outdir
        self.checks, self.proc, self.srv = [], None, None
        self.tmp = tempfile.mkdtemp(prefix="au8000-wl-")
        self.sock = os.path.join(self.tmp, "wayland-test")
        self.log = []
        self.t0 = time.monotonic()
        self.exit = None
        self.elapsed = None

    def expect(self, cond, text):
        self.checks.append((bool(cond), text))
        return bool(cond)

    def server(self, globals_spec, **kw):
        self.srv = FakeCompositor(self.sock, globals_spec, log=self.log, **kw)
        return self.srv

    def start(self, *args):
        os.makedirs(self.outdir, exist_ok=True)
        self.out = open(os.path.join(self.outdir, "client.stdout"), "wb")
        self.err = open(os.path.join(self.outdir, "client.stderr"), "wb")
        self.argv = [self.binary, "--path", self.sock, "--max-seconds", CLIENT_MAX_SECONDS] + list(args)
        self.t0 = time.monotonic()
        self.proc = subprocess.Popen(self.argv, stdout=self.out, stderr=self.err, start_new_session=True,
                                     env={"PATH": "/usr/bin:/bin", "TZ": "UTC"})
        accepted = self.srv.accept(5.0)
        self.expect(accepted, "client connected to the private socket")
        return accepted

    def running(self):
        return self.proc is not None and self.proc.poll() is None

    def wait_exit(self, within):
        end = time.monotonic() + within
        while time.monotonic() < end and self.running():
            self.srv.pump(0.02)
        if self.running():
            return None
        self.exit = self.proc.returncode
        self.elapsed = time.monotonic() - self.t0
        return self.exit

    def wait_frames(self, n, timeout=5.0):
        return self.srv.wait(lambda: len(self.srv.frames) >= n, timeout)

    def stdout(self):
        self.out.flush()
        with open(os.path.join(self.outdir, "client.stdout"), "rb") as f:
            return f.read().decode("utf-8", "replace")

    def stderr(self):
        self.err.flush()
        with open(os.path.join(self.outdir, "client.stderr"), "rb") as f:
            return f.read().decode("utf-8", "replace")

    def quit_with_esc(self, within=3.0):
        if self.srv.keyboards:
            self.srv.key(ESC)
        return self.wait_exit(within)

    def finish(self):
        killed = False
        if self.proc is not None and self.proc.poll() is None:
            try:
                os.killpg(self.proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            killed = True
        if self.proc is not None:
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                pass
            if self.exit is None:
                self.exit = self.proc.returncode
                self.elapsed = time.monotonic() - self.t0
            self.out.close()
            self.err.close()
        if self.srv:
            self.srv.shutdown()
        shutil.rmtree(self.tmp, ignore_errors=True)
        return killed


# ------------------------------------------------------------------ helpers

def bound_ifaces(c):
    return [e["args"][1] for e in c.log if e.get("dir") == "request" and e.get("name") == "bind"]


def requests(c, name=None, iface=None):
    return [e for e in c.log if e.get("dir") == "request" and (name is None or e.get("name") == name)
            and (iface is None or e.get("iface") == iface)]


def normal_run(c, globals_spec, args=(), backend="xdg-shell", **kw):
    srv = c.server(globals_spec, **kw)
    if not c.start(*args):
        return srv
    c.expect(c.wait_frames(1), "first frame committed")
    c.expect(c.quit_with_esc() == 0, f"exit 0 after Esc (got {c.exit})")
    c.expect(f"WAYLAND_BACKEND={backend}" in c.stdout(), f"client reports backend {backend}")
    c.expect(not srv.violations, f"no protocol violations ({srv.violations[:3]})")
    return srv


def expect_fast_failure(c, within, codes=None, diag=None):
    code = c.wait_exit(within)
    c.expect(code is not None, f"client terminated within {within:.0f}s")
    if code is not None:
        c.expect(code != 0 if codes is None else code in codes,
                 f"exit status {code} is {'nonzero' if codes is None else 'in ' + str(codes)}")
    if diag:
        text = c.stdout() + c.stderr()
        c.expect(diag in text, f"diagnostic contains {diag!r}")


# -------------------------------------------------------------------- cases

def case_registry_xdg_only(c):
    srv = normal_run(c, [COMP, SHM, XDG, SEAT])
    c.expect("xdg_wm_base" in bound_ifaces(c) and "wl_shell" not in bound_ifaces(c), "bound xdg_wm_base only")


def case_registry_legacy_only(c):
    srv = normal_run(c, [COMP, SHM, SHELL, SEAT], backend="wl_shell")
    c.expect(requests(c, "set_fullscreen", "wl_shell_surface"), "wl_shell_surface.set_fullscreen sent")


def case_registry_both_auto(c):
    normal_run(c, [COMP, SHM, SHELL, XDG, SEAT])
    c.expect("wl_shell" not in bound_ifaces(c), "auto prefers xdg-shell and does not bind wl_shell")


def case_registry_both_force_legacy(c):
    normal_run(c, [COMP, SHM, SHELL, XDG, SEAT], args=("--shell", "legacy"), backend="wl_shell")
    c.expect("xdg_wm_base" not in bound_ifaces(c), "--shell legacy does not bind xdg_wm_base")


def case_registry_both_force_xdg(c):
    normal_run(c, [COMP, SHM, SHELL, XDG, SEAT], args=("--shell", "xdg"))


def case_registry_with_policy(c):
    normal_run(c, [COMP, SHM, XDG, SEAT, POLICY])
    c.expect(len(requests(c, iface="tizen_policy")) >= 4, "tizen_policy requests sent (set_appid, set_type, activate x2)")


def case_force_xdg_unavailable(c):
    c.server([COMP, SHM, SHELL, SEAT])
    c.start("--shell", "xdg")
    expect_fast_failure(c, 5, codes=(4,), diag="xdg-shell unavailable")
    c.expect(not requests(c, "create_surface"), "no surface created")


def case_force_legacy_unavailable(c):
    c.server([COMP, SHM, XDG, SEAT])
    c.start("--shell", "legacy")
    expect_fast_failure(c, 5, codes=(4,), diag="missing")


def case_policy_old_version(c):
    normal_run(c, [COMP, SHM, XDG, SEAT, ("tizen_policy", 6)])
    c.expect(not requests(c, iface="tizen_policy"), "no tizen_policy opcode-39 requests on an older policy version")


def case_missing_shm(c):
    c.server([COMP, XDG, SEAT])
    c.start()
    expect_fast_failure(c, 5, codes=(4,), diag="missing")


def case_missing_compositor(c):
    c.server([SHM, XDG, SHELL, SEAT])
    c.start()
    expect_fast_failure(c, 5, codes=(4,), diag="missing")


def case_bad_shell_argument(c):
    c.server([COMP, SHM, XDG])
    os.makedirs(c.outdir, exist_ok=True)
    c.out = open(os.path.join(c.outdir, "client.stdout"), "wb")
    c.err = open(os.path.join(c.outdir, "client.stderr"), "wb")
    c.argv = [c.binary, "--path", c.sock, "--shell", "bogus"]
    c.t0 = time.monotonic()
    c.proc = subprocess.Popen(c.argv, stdout=c.out, stderr=c.err, start_new_session=True)
    expect_fast_failure(c, 5, codes=(2,), diag="--shell must be")


def case_no_seat_close_event(c):
    srv = c.server([COMP, SHM, XDG])
    if not c.start():
        return
    c.expect(c.wait_frames(1), "first frame without a seat")
    c.expect("keyboard=no" in c.stdout(), "client reports keyboard=no")
    srv.event(srv.toplevels[0], 1)  # xdg_toplevel.close
    c.expect(c.wait_exit(3) == 0, f"xdg_toplevel.close ends the client with status 0 (got {c.exit})")


def case_bind_versions(c):
    srv = c.server([("wl_compositor", 3), SHM, XDG, ("wl_seat", 3)])
    if not c.start():
        return
    srv.wait(lambda: len(srv.frames) >= 1 or not c.running(), 5)
    bad = [v for v in srv.violations if "version" in v]
    c.expect(not bad, f"every bind version <= advertised ({bad[:2]})")
    if c.running():
        c.quit_with_esc()


def case_server_never_replies(c):
    srv = c.server([COMP, SHM, XDG])
    srv.rq_wl_display_sync = lambda obj, cb: srv.objects.__setitem__(cb, "wl_callback")
    if not c.start():
        return
    expect_fast_failure(c, 28, codes=(3,), diag="registry failed")
    c.expect(c.elapsed is not None and c.elapsed < 25, f"bounded setup timeout ({c.elapsed and round(c.elapsed, 1)}s)")


def case_xdg_handshake(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.expect(c.wait_frames(1), "first frame committed")
    reqs = [e for e in c.log if e.get("dir") == "request"]
    names = [(e["iface"], e.get("name")) for e in reqs]
    first_commit = names.index(("wl_surface", "commit")) if ("wl_surface", "commit") in names else -1
    first_attach = names.index(("wl_surface", "attach")) if ("wl_surface", "attach") in names else -1
    first_ack = names.index(("xdg_surface", "ack_configure")) if ("xdg_surface", "ack_configure") in names else -1
    c.expect(0 <= first_commit < first_ack < first_attach, f"order: empty commit {first_commit} < ack {first_ack} < attach {first_attach}")
    acks = requests(c, "ack_configure")
    xid = next(iter(srv.xdg_surfaces))
    c.expect(acks and all(a["obj"] == xid for a in acks), "ack_configure sent on the xdg_surface object")
    c.expect(acks and acks[0]["args"][0] in srv.configure_serials, "ack serial matches the configure serial")
    tl = requests(c, iface="xdg_toplevel")
    c.expect({e.get("name") for e in tl} >= {"set_title", "set_app_id", "set_fullscreen"},
             "xdg_toplevel title, app_id and fullscreen requested on the toplevel object")
    c.expect(not requests(c, iface="wl_shell_surface"), "no wl_shell requests on the xdg path")
    # A later configure is acknowledged with its own serial.
    serial = srv.send_configure()
    c.expect(srv.wait(lambda: any(s == serial for _, s in srv.acks), 2), "re-configure acknowledged with the new serial")
    c.expect(c.quit_with_esc() == 0, "exit 0")
    c.expect(not srv.violations, f"no violations ({srv.violations[:3]})")


def case_configure_withheld(c):
    srv = c.server([COMP, SHM, XDG, SEAT], auto_configure=False)
    if not c.start():
        return
    expect_fast_failure(c, 8, codes=(6,), diag="xdg configure failed")
    c.expect(not srv.attaches or all(b == 0 for _, b, _ in srv.attaches), "no buffer attached without configure")


def case_ping_xdg(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    serial, data = srv.ping_message()
    srv.send_raw(data)
    ok = srv.wait(lambda: (srv.wm_base, serial) in srv.pongs, 2)
    c.expect(ok, "xdg_wm_base.ping answered by pong on the xdg_wm_base object with the same serial")
    c.quit_with_esc()
    c.expect(not srv.violations, f"no violations ({srv.violations[:3]})")


def case_ping_legacy(c):
    srv = c.server([COMP, SHM, SHELL, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    serial, data = srv.ping_message(srv.shell_surfaces[0])
    srv.send_raw(data)
    c.expect(srv.wait(lambda: (srv.shell_surfaces[0], serial) in srv.pongs, 2),
             "wl_shell_surface.ping answered on the shell surface with the same serial")
    c.quit_with_esc()
    c.expect(not srv.violations, f"no violations ({srv.violations[:3]})")


def case_buffers_withheld(c):
    srv = c.server([COMP, SHM, XDG, SEAT], release="withhold")
    if not c.start():
        return
    c.expect(c.wait_frames(1), "frame 1")
    srv.key(RIGHT)
    c.expect(c.wait_frames(2), "frame 2 drawn into the second buffer")
    f = srv.frames
    c.expect(len(f) >= 2 and f[0]["buffer"] != f[1]["buffer"], "frames 1 and 2 use different buffers")
    srv.key(RIGHT)  # both buffers held: the client must not draw
    attaches_before = len(srv.attaches)
    t_end = time.monotonic() + 1.5
    while time.monotonic() < t_end:
        srv.pump(0.05)
        srv.check_held_unchanged()
    c.expect(len(srv.attaches) == attaches_before, "no attach while both buffers are held")
    c.expect(not srv.violations, f"held buffers neither overwritten nor re-attached ({srv.violations[:3]})")
    first = f[0]["buffer"]
    srv.release(first)
    c.expect(c.wait_frames(3, 3), "release of buffer 1 lets rendering resume")
    if len(srv.frames) >= 3:
        c.expect(srv.frames[2]["buffer"] == first, "the released buffer is the one reused")
        c.expect([x["focus"] for x in srv.frames[:3]] == [0, 1, 2],
                 f"pixel check: focused tile per frame is 0,1,2 (got {[x['focus'] for x in srv.frames[:3]]})")
        c.expect(len({x["sha"] for x in srv.frames[:3]}) == 3, "frame checksums differ (sha256 recorded in log)")
    c.quit_with_esc()
    c.expect(not srv.violations, f"no violations ({srv.violations[:3]})")


def case_buffers_auto_release(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    for _ in range(9):
        n = len(srv.frames)
        srv.key(RIGHT)
        srv.wait(lambda: len(srv.frames) > n, 2)
    c.expect(len(srv.frames) >= 10, f"10 frames with compositor releases ({len(srv.frames)})")
    c.expect(srv.frames[-1]["focus"] == 9 % 4, f"last frame shows focus tile {9 % 4} (got {srv.frames[-1]['focus']})")
    c.quit_with_esc()
    m = re.search(r"frames=(\d+) releases=(\d+)", c.stdout())
    c.expect(m and int(m.group(1)) == len(srv.frames), "client frame count matches frames received")
    sent_releases = sum(1 for e in c.log if e.get("dir") == "event" and e.get("iface") == "wl_buffer")
    c.expect(m and int(m.group(2)) == sent_releases, f"client counted every release ({m and m.group(2)} of {sent_releases})")
    c.expect(not srv.violations, f"no violations ({srv.violations[:3]})")


def case_fragmented_configure(c):
    srv = c.server([COMP, SHM, XDG, SEAT], auto_configure=False)
    if not c.start():
        return
    xs = None
    if srv.wait(lambda: any(x["initial_commit"] for x in srv.xdg_surfaces.values()), 3):
        serial, data = srv.configure_message()
        srv.send_raw(data, chunk=1, gap=0.003)  # every byte in its own write
        c.expect(srv.wait(lambda: (next(iter(srv.xdg_surfaces)), serial) in srv.acks, 3),
                 "configure sent one byte per write is acknowledged once with the right serial")
        c.expect(c.wait_frames(1), "frame after fragmented configure")
        c.expect(len(srv.acks) == 1, f"exactly one ack ({len(srv.acks)})")
    else:
        c.expect(False, "initial commit seen")
    serial, data = srv.ping_message()
    srv.send_raw(data, chunk=3, gap=0.01)  # splits the header
    c.expect(srv.wait(lambda: (srv.wm_base, serial) in srv.pongs, 2), "ping split across its header is answered")
    c.quit_with_esc()
    c.expect(not srv.violations, f"no violations ({srv.violations[:3]})")


def case_batched_messages(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    s1, p1 = srv.ping_message()
    s2, conf = srv.configure_message()
    s3, p2 = srv.ping_message()
    n = len(srv.frames)
    srv.send_raw(p1 + conf + srv.key_message(RIGHT) + p2)  # four messages, one write
    c.expect(srv.wait(lambda: {(srv.wm_base, s1), (srv.wm_base, s3)} <= set(srv.pongs), 2), "both pings in one write answered")
    c.expect(srv.wait(lambda: any(s == s2 for _, s in srv.acks), 2), "configure in the same write acknowledged")
    c.expect(srv.wait(lambda: len(srv.frames) > n and srv.frames[-1]["focus"] == 1, 2), "key in the same write rendered (focus 1)")
    c.quit_with_esc()
    c.expect(not srv.violations, f"no violations ({srv.violations[:3]})")


def fd_count(pid):
    try:
        return len(os.listdir(f"/proc/{pid}/fd"))
    except OSError:
        return -1


def case_received_fds_closed(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    srv.wait(lambda: False, 0.2)
    before = fd_count(c.proc.pid)
    for _ in range(24):
        r, w = os.pipe()
        os.close(w)
        srv.event(srv.keyboards[0], 0, u32(1) + u32(16), fds=(r,))  # wl_keyboard.keymap
        os.close(r)
    serial, data = srv.ping_message()
    srv.send_raw(data)
    c.expect(srv.wait(lambda: (srv.wm_base, serial) in srv.pongs, 2), "still responsive after 24 fd-carrying events")
    after = fd_count(c.proc.pid)
    c.expect(before > 0 and after == before, f"client fd count unchanged ({before} -> {after})")
    c.quit_with_esc()


def case_clean_close_after_map(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    wait_idle(c)  # close while the client has nothing to send, so only EOF can end it
    srv.close()
    cpu0, t0 = cpu_seconds(c.proc.pid), time.monotonic()
    time.sleep(1.0)
    cpu1 = cpu_seconds(c.proc.pid)
    if cpu0 is not None and cpu1 is not None:
        share = (cpu1 - cpu0) / (time.monotonic() - t0)
        c.expect(share < 0.5, f"client CPU after close {share:.0%} of one core (busy loop if high)")
    expect_fast_failure(c, 3)


def cpu_seconds(pid):
    try:
        with open(f"/proc/{pid}/stat") as f:
            fields = f.read().rsplit(")", 1)[1].split()
        if fields[0] == "Z":
            return None
        return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")
    except (OSError, IndexError, ValueError):
        return None


def wait_idle(c, quiet=0.6, limit=4.0):
    """Pump until no request has arrived for `quiet` seconds."""
    end = time.monotonic() + limit
    while time.monotonic() < end:
        n = len(c.log)
        c.srv.wait(lambda: False, quiet)
        if len(c.log) == n:
            return True
    return False


def case_close_during_setup(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    srv.rq_wl_display_get_registry = lambda obj, reg: srv.close()
    if not c.start():
        return
    expect_fast_failure(c, 5)


def malformed(c, raw, within=3):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    srv.send_raw(raw)
    expect_fast_failure(c, within)


def case_malformed_short_length(c):
    malformed(c, u32(1) + u32((4 << 16) | 1))  # size 4 < header


def case_malformed_huge_length(c):
    malformed(c, u32(1) + u32((0xFFF0 << 16) | 1) + b"\0" * 64)


def case_malformed_unaligned_length(c):
    # A 10-byte message (Wayland sizes are multiples of 4) followed by a valid
    # ping: a lenient parser desynchronises instead of failing.
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    wait_idle(c)
    _, ping = srv.ping_message()
    srv.send_raw(u32(srv.wm_base) + u32((10 << 16) | 0) + b"\0\0" + ping)
    expect_fast_failure(c, 3)


def case_truncated_ping(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    srv.send_raw(msg(srv.wm_base, 0))  # xdg_wm_base.ping without its serial
    expect_fast_failure(c, 3)


def case_truncated_legacy_ping(c):
    srv = c.server([COMP, SHM, SHELL, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    srv.send_raw(msg(srv.shell_surfaces[0], 0))  # ping without serial
    c.expect(srv.wait(lambda: False, 0.5) or not srv.pongs, f"no pong with a garbage serial ({srv.pongs})")
    expect_fast_failure(c, 3)


def case_display_error(c):
    srv = c.server([COMP, SHM, XDG, SEAT])
    if not c.start():
        return
    c.wait_frames(1)
    srv.event(1, 0, u32(1) + u32(7) + wstr("synthetic failure"))
    expect_fast_failure(c, 3, codes=(1,), diag="DISPLAY ERROR object=1 code=7")


CASES = [
    ("registry-xdg-only", case_registry_xdg_only),
    ("registry-legacy-only", case_registry_legacy_only),
    ("registry-both-auto", case_registry_both_auto),
    ("registry-both-force-legacy", case_registry_both_force_legacy),
    ("registry-both-force-xdg", case_registry_both_force_xdg),
    ("registry-tizen-policy", case_registry_with_policy),
    ("policy-old-version", case_policy_old_version),
    ("force-xdg-unavailable", case_force_xdg_unavailable),
    ("force-legacy-unavailable", case_force_legacy_unavailable),
    ("missing-wl-shm", case_missing_shm),
    ("missing-wl-compositor", case_missing_compositor),
    ("bad-shell-argument", case_bad_shell_argument),
    ("no-seat-close-event", case_no_seat_close_event),
    ("bind-versions", case_bind_versions),
    ("server-never-replies", case_server_never_replies),
    ("xdg-handshake", case_xdg_handshake),
    ("xdg-configure-withheld", case_configure_withheld),
    ("ping-xdg", case_ping_xdg),
    ("ping-legacy", case_ping_legacy),
    ("buffers-withheld", case_buffers_withheld),
    ("buffers-auto-release", case_buffers_auto_release),
    ("fragmented-messages", case_fragmented_configure),
    ("batched-messages", case_batched_messages),
    ("received-fds-closed", case_received_fds_closed),
    ("clean-close-after-map", case_clean_close_after_map),
    ("close-during-setup", case_close_during_setup),
    ("malformed-short-length", case_malformed_short_length),
    ("malformed-huge-length", case_malformed_huge_length),
    ("malformed-unaligned-length", case_malformed_unaligned_length),
    ("truncated-xdg-ping", case_truncated_ping),
    ("truncated-legacy-ping", case_truncated_legacy_ping),
    ("display-error", case_display_error),
]
SLOW = {"server-never-replies": 32.0}

# Intentionally broken copies: (name, description, [(old, new)], target cases)
MUTANTS = [
    ("reuse-busy-buffer", "render into the next buffer even if the compositor still holds it",
     [("int slot = buffer_busy[0] ? 1 : 0;", "int slot = (int)(frames_committed % BUFFER_COUNT);"),
      ("if (!buffer_busy[slot]) {", "if (1) {")], ["buffers-withheld"]),
    ("no-ack-configure", "never send xdg_surface.ack_configure",
     [("m_init(&m, id_xdg_surface, 4); m_word(&m, rd32(msg + 8));", "(void)m;"),
      ("if (m_send(&m, -1)) running = 0;\n        xdg_configured", "xdg_configured")], ["xdg-handshake"]),
    ("no-xdg-pong", "ignore xdg_wm_base.ping",
     [("m_init(&m, id_xdg_wm, 3); m_word(&m, rd32(msg + 8)); m_send(&m, -1);", "(void)m;")], ["ping-xdg"]),
    ("partial-message-fatal", "treat an incomplete message in the buffer as a transport error",
     [("if (off + size > rxhave)\n                break;", "if (off + size > rxhave)\n                return -1;")],
     ["fragmented-messages"]),
]


# --------------------------------------------------------------- execution

def run(cmd, timeout):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        return "timeout", str(e)


def sha_file(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def build(srcdir, binary, logdir, label):
    cmd = [ZIG, "cc"] + CFLAGS + ["-o", binary, os.path.join(srcdir, "tvui-prototype.c")]
    status, out = run(cmd, BUILD_TIMEOUT)
    with open(os.path.join(logdir, f"build-{label}.log"), "w") as f:
        f.write("$ " + " ".join(cmd) + "\n" + out + f"\n[exit {status}]\n")
    return status == 0, cmd


def run_case(name, fn, binary, outdir):
    c = Case(name, binary, outdir)
    error = None
    try:
        fn(c)
    except Exception as e:  # harness error: report, never pass
        error = f"{type(e).__name__}: {e}"
        c.expect(False, f"harness exception {error}")
    finally:
        deadline = SLOW.get(name, CASE_TIMEOUT)
        if c.running() and time.monotonic() - c.t0 < deadline:
            c.wait_exit(max(0.0, deadline - (time.monotonic() - c.t0)))
        killed = c.finish()
    tmp_gone = not os.path.exists(c.tmp)
    if killed:
        c.expect(False, "client still running at the case deadline (killed)")
    c.expect(tmp_gone, "private socket directory removed")
    result = {
        "case": name, "pass": all(ok for ok, _ in c.checks), "exit": c.exit,
        "seconds": round(c.elapsed, 2) if c.elapsed is not None else None, "killed": killed,
        "checks": [{"ok": ok, "text": t} for ok, t in c.checks],
        "violations": c.srv.violations if c.srv else [], "frames": [
            {"buffer": f["buffer"], "sha256": f["sha"], "focus": f["focus"]} for f in (c.srv.frames if c.srv else [])],
        "argv": getattr(c, "argv", None), "tmpdir": c.tmp,
    }
    with open(os.path.join(outdir, "protocol.jsonl"), "w") as f:
        for e in c.log:
            f.write(json.dumps(e) + "\n")
    with open(os.path.join(outdir, "result.json"), "w") as f:
        json.dump(result, f, indent=2)
    return result


def leftover_processes(binaries):
    found = []
    for p in glob.glob("/proc/[0-9]*/exe"):
        try:
            if os.readlink(p) in binaries:
                found.append(p.split("/")[2])
        except OSError:
            pass
    return found


def main():
    if os.name == "nt":
        return subprocess.call(["wsl.exe", "-d", "archlinux", "--", "python3",
                                f"{ROOT}/tools/tests/wayland/run-wayland-tests.py"] + sys.argv[1:])
    args = sys.argv[1:]
    only, srcdir, mutants, strict = [], f"{ROOT}/tools", False, False
    while args:
        a = args.pop(0)
        if a == "--case" and args:
            only.append(args.pop(0))
        elif a == "--source" and args:
            srcdir = os.path.abspath(args.pop(0))
        elif a == "--mutants":
            mutants = True
        elif a == "--strict":
            strict = True
        elif a == "--list":
            for n, _ in CASES:
                print(n, "(known: " + KNOWN[n] + ")" if n in KNOWN else "")
            for m in MUTANTS:
                print("mutant", m[0], "->", ",".join(m[3]))
            return 0
        else:
            print(__doc__)
            return 4
    names = [n for n, _ in CASES]
    for n in only:
        if n not in names:
            print(f"unknown case {n}")
            return 4
    if not os.access(ZIG, os.X_OK):
        print(f"compiler missing: {ZIG}")
        return 4

    run_id = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    outroot = f"{OUTROOT}/{run_id}"
    os.makedirs(outroot, exist_ok=True)
    tag = "alt" if srcdir != f"{ROOT}/tools" else "live"
    binary = f"{ROOT}/local/build/wayland-test-client-{tag}"
    summary = {"run_id": run_id, "source": srcdir, "strict": strict,
               "source_sha256": {s: sha_file(os.path.join(srcdir, s)) for s in SOURCES},
               "cases": [], "mutants": []}
    ok, cmd = build(srcdir, binary, outroot, tag)
    summary["build"] = " ".join(cmd)
    print("BUILD", "ok" if ok else "FAILED", " ".join(cmd))
    if not ok:
        json.dump(summary, open(f"{outroot}/summary.json", "w"), indent=2)
        return 2
    summary["binary_sha256"] = sha_file(binary)
    tmp_before = set(glob.glob("/tmp/au8000-wl-*"))

    worst = 0
    selected = [(n, f) for n, f in CASES if not only or n in only]
    for name, fn in selected:
        r = run_case(name, fn, binary, f"{outroot}/{tag}/{name}")
        status = "PASS" if r["pass"] else ("KNOWN" if name in KNOWN else "FAIL")
        r["status"] = status
        if name in KNOWN:
            r["known_defect"] = KNOWN[name]
        summary["cases"].append(r)
        if status == "FAIL" or (status == "KNOWN" and strict):
            worst = 1
        extra = f"  [{KNOWN[name]}]" if status == "KNOWN" else ""
        print(f"{status:5} {name:28} exit={r['exit']!s:5} {r['seconds']!s:>6}s{extra}")
        if not r["pass"]:
            for ch in r["checks"]:
                if not ch["ok"]:
                    print(f"        - {ch['text']}")

    binaries = {binary}
    if mutants:
        for mname, desc, edits, targets in MUTANTS:
            mdir = tempfile.mkdtemp(prefix="au8000-wl-src-")
            try:
                for s in SOURCES:
                    shutil.copy(os.path.join(srcdir, s), mdir)
                path = os.path.join(mdir, "tvui-prototype.c")
                text = open(path, encoding="utf-8").read()
                applicable = all(old in text for old, _ in edits)
                entry = {"mutant": mname, "description": desc, "targets": targets}
                if not applicable:
                    entry["result"] = "not-applicable (source changed)"
                    worst = max(worst, 1)
                    print(f"MUTANT {mname:24} NOT APPLICABLE: pattern not found in source")
                else:
                    for old, new in edits:
                        text = text.replace(old, new, 1)
                    open(path, "w", encoding="utf-8").write(text)
                    mbin = f"{ROOT}/local/build/wayland-test-client-mutant-{mname}"
                    binaries.add(mbin)
                    bok, _ = build(mdir, mbin, outroot, f"mutant-{mname}")
                    if not bok:
                        entry["result"] = "build-failed"
                        worst = max(worst, 2)
                    else:
                        res = [run_case(t, dict(CASES)[t], mbin, f"{outroot}/mutant-{mname}/{t}") for t in targets]
                        killed = [r["case"] for r in res if not r["pass"]]
                        entry["result"] = "killed" if killed else "survived"
                        entry["caught_by"] = killed
                        entry["failed_checks"] = [ch["text"] for r in res for ch in r["checks"] if not ch["ok"]][:5]
                        if not killed:
                            worst = max(worst, 1)
                    print(f"MUTANT {mname:24} {entry['result'].upper()}"
                          + (f" by {','.join(entry.get('caught_by', []))}: {entry['failed_checks'][0]}"
                             if entry.get("caught_by") else ""))
                summary["mutants"].append(entry)
            finally:
                shutil.rmtree(mdir, ignore_errors=True)

    leftovers_tmp = sorted(set(glob.glob("/tmp/au8000-wl-*")) - tmp_before)
    leftovers_proc = leftover_processes(binaries)
    summary["cleanup"] = {"tmp_dirs_left": leftovers_tmp, "client_processes_left": leftovers_proc,
                          "clients_killed_at_deadline": [r["case"] for r in summary["cases"] if r["killed"]]}
    if leftovers_tmp or leftovers_proc:
        worst = max(worst, 1)
    counts = {s: sum(1 for r in summary["cases"] if r["status"] == s) for s in ("PASS", "FAIL", "KNOWN")}
    summary["counts"] = counts
    summary["exit"] = worst
    for path in (f"{outroot}/summary.json", f"{OUTROOT}/latest.json"):
        with open(path, "w") as f:
            json.dump(summary, f, indent=2)
    print(f"CLEANUP tmp_dirs_left={len(leftovers_tmp)} client_processes_left={len(leftovers_proc)}")
    print(f"RESULT exit={worst} pass={counts['PASS']} fail={counts['FAIL']} known={counts['KNOWN']} "
          f"logs={os.path.relpath(outroot, ROOT)}")
    return worst


if __name__ == "__main__":
    sys.exit(main())
