"""Real-process tier: production launcher + two-client focus compositor + real SDK GUI child.

The launcher is the unmodified production binary (built from the snapshot),
run inside sandbox.sh with --direct-input --input-path <private FIFO> where a
case needs raw input. Raw records are written to the FIFO; Wayland keys are
delivered by FocusCompositor only to the focused client. The GUI app is the
real SDK Text Viewer installed as fixture package gf-text and started by the
launcher's own package command. State is read through the launcher's control
socket (tools/app-control/appctl.py, read-only use).

Each case returns dicts {tier, build, id, pass, text}; [DEFECT-..] cases assert
the correct behaviour, so a reproduced defect fails.
"""
import os
import signal
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "tests", "wayland"))
sys.path.insert(0, os.path.join(ROOT, "tools", "app-control"))
from focuscomp import FocusCompositor  # noqa: E402
from appctl import SocketTransport, parse_kv, ControlError  # noqa: E402

ENTER, RIGHT, UP, DOWN, BACK = 28, 106, 103, 108, 158
PKG_ORDER_HINT = ["gf-cli", "gf-fail", "gf-gui", "gf-short", "gf-text"]


def alive(pid):
    try:
        with open(f"/proc/{pid}/stat") as f:
            s = f.read()
        return s[s.rfind(")") + 2] != "Z"
    except OSError:
        return False


def fd_targets(pid):
    out = []
    try:
        for n in os.listdir(f"/proc/{pid}/fd"):
            try:
                out.append(os.readlink(f"/proc/{pid}/fd/{n}"))
            except OSError:
                pass
    except OSError:
        pass
    return out


class Session:
    def __init__(self, ctx, name, direct, send_leave=True, focus_on_map=True):
        self.ctx, self.name = ctx, name
        self.dir = tempfile.mkdtemp(prefix="au8000-gf-rt-")
        os.chmod(self.dir, 0o700)
        self.wl_path = os.path.join(self.dir, "wl")
        self.ctl = os.path.join(self.dir, "ctl")
        self.fifo = os.path.join(self.dir, "raw")
        self.logdir = os.path.join(ctx["logdir"], name)
        os.makedirs(self.logdir, exist_ok=True)
        self.comp = FocusCompositor(self.wl_path, send_leave=send_leave, focus_on_map=focus_on_map)
        self.comp.start()
        self.raw_fd = None
        argv = ["sh", ctx["sandbox"], ctx["stage"]] + ctx["env"] + [
            f"WAYLAND_DISPLAY={self.wl_path}", f"XDG_RUNTIME_DIR={self.dir}", f"HOME={self.dir}",
            ctx["launcher"], "--path", self.wl_path, "--control", self.ctl, "--max-seconds", "120"]
        if direct:
            os.mkfifo(self.fifo, 0o600)
            self.raw_fd = os.open(self.fifo, os.O_RDWR | os.O_NONBLOCK)  # keeps a writer: no early EOF
            argv += ["--direct-input", "--input-path", self.fifo]
        self.out = open(os.path.join(self.logdir, "launcher.out"), "wb")
        self.proc = subprocess.Popen(argv, stdout=self.out, stderr=subprocess.STDOUT, start_new_session=True)
        self.t = SocketTransport(self.ctl, timeout=3)
        self.outside = []

    # ------------------------------------------------------------ helpers
    def status(self):
        try:
            return parse_kv(self.t.request(1)[1])
        except ControlError:
            return {}

    def wait(self, pred, timeout=5.0):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            st = self.status()
            if st and pred(st):
                return st
            time.sleep(0.03)
        return None

    def ready(self):
        ok = self.comp.wait(lambda s: s.focus is not None and s.focus.index == 0, 10)
        return ok and self.wait(lambda st: st.get("version") == "1", 10) is not None

    def raw(self, code, value):
        rec = struct.pack("<IIHHi", 0, 0, 1, code, value) + struct.pack("<IIHHi", 0, 0, 0, 0, 0)
        os.write(self.raw_fd, rec)

    def wl(self, code, state):
        return self.comp.call(lambda s: s.key(code, state))

    def press(self, code, direct):
        """One physical press: in direct mode the Wayland mirror arrives first (realistic order)."""
        if direct:
            n = int(self.status().get("direct_key_events", "0"))
            self.wl(code, 1)
            self.raw(code, 1)
            self.wait(lambda st: int(st.get("direct_key_events", "0")) > n, 3)
            self.raw(code, 0)
            self.wl(code, 0)
            self.wait(lambda st: int(st.get("direct_key_events", "0")) > n + 1 or st.get("direct_input_active") == "0", 3)
        else:
            self.wl(code, 1)
            self.wl(code, 0)
            time.sleep(0.15)

    def to_apps(self, direct):
        for _ in range(3):
            self.press(RIGHT, direct)
        self.press(ENTER, direct)
        return self.wait(lambda st: st.get("panel") == "apps", 3) is not None

    def focus_app(self, app, direct):
        for _ in range(16):
            if self.status().get("app_focus") == app:
                return True
            self.press(DOWN, direct)
        return self.status().get("app_focus") == app

    def gui_client(self):
        return self.comp.call(lambda s: s.clients[1] if len(s.clients) > 1 else None)

    def gui_mapped_and_focused(self):
        return self.comp.call(lambda s: len(s.clients) > 1 and s.clients[-1].mapped_surface is not None
                              and s.focus is s.clients[-1])

    def launcher_fds(self):
        return len(fd_targets(self.proc.pid))

    def close(self):
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                os.killpg(self.proc.pid, signal.SIGKILL)
                self.proc.wait(5)
        for c in self.comp.clients:
            if c.pid and c.pid != self.proc.pid and alive(c.pid):
                try:
                    os.kill(c.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
        for p in self.outside:
            if p.poll() is None:
                p.kill()
                p.wait(5)
        if self.raw_fd is not None:
            try:
                os.close(self.raw_fd)
            except OSError:
                pass
        trace = self.comp.events
        self.comp.stop()
        self.out.close()
        with open(os.path.join(self.logdir, "focus-trace.txt"), "w") as f:
            f.write("\n".join(f"{t} {e}" for t, e in trace) + "\n")
        import shutil
        shutil.rmtree(self.dir, ignore_errors=True)
        return self.proc.returncode


def case(results, cid, ok, text, note=""):
    results.append({"tier": "real", "build": "launcher-ubsan", "id": cid, "pass": bool(ok),
                    "text": text + (f" ({note})" if note else "")})
    print(f"REAL {cid} {'PASS' if ok else 'FAIL'} {text} {note}", flush=True)


def launch_gui(s, direct):
    """Launch the focused package with Enter; mirror ordering as a real press."""
    if direct:
        s.wl(ENTER, 1)             # mirror first: ignored while direct input is active
        s.raw(ENTER, 1)
    else:
        s.wl(ENTER, 1)
    st = s.wait(lambda st: st.get("gui_running") == "1" or st.get("gui_has_exit_status") == "1", 5)
    return st


def r1_happy(ctx, res):
    s = Session(ctx, "R1-direct-happy", direct=True)
    try:
        ok = s.ready() and s.to_apps(True) and s.focus_app("gf-text", True)
        launch_gui(s, True)
        mapped = s.comp.wait(lambda c: len(c.clients) > 1 and c.clients[-1].mapped_surface is not None
                             and c.focus is c.clients[-1], 10)
        s.raw(ENTER, 0)
        s.wl(ENTER, 0)             # release now goes to the focused GUI
        st = s.status()
        handoff = st.get("direct_input_active") == "0" and st.get("direct_gui_handoff") == "1"
        gui = s.gui_client()
        targets = fd_targets(gui.pid) if gui else []
        sockets = sum(1 for t in targets if t.startswith("socket:"))
        leaked = [t for t in targets if t in (s.fifo, s.ctl) or "raw" in os.path.basename(t)]
        frames0 = s.comp.call(lambda c: len(c.clients[-1].frames))
        s.wl(DOWN, 1); s.wl(DOWN, 0)
        gui_redrew = s.comp.wait(lambda c: len(c.clients[-1].frames) > frames0, 3)
        unchanged = s.status().get("app_focus") == "gf-text"
        s.wl(BACK, 1)
        exited = s.wait(lambda st: st.get("gui_running") == "0" and st.get("gui_has_exit_status") == "1", 5)
        s.wl(BACK, 0)
        refocus = s.comp.wait(lambda c: c.focus is not None and c.focus.index == 0, 3)
        s.wl(UP, 1); s.wl(UP, 0)
        after = s.wait(lambda st: st.get("app_focus") != "gf-text", 3)
        time.sleep(0.3)
        once = s.status().get("app_focus") == "gf-stubborn"   # catalog neighbour of gf-text (sorted ids)
        case(res, "R1", ok and mapped and handoff and sockets == 1 and not leaked and gui_redrew and unchanged
             and exited and exited.get("gui_exit_status") == "0" and refocus and after and once,
             "direct mode: raw Enter launches real Text Viewer, focus moves, GUI gets keys, Back closes it, "
             "launcher gets focus back and Up acts exactly once",
             f"mapped={bool(mapped)} handoff={handoff} gui_sockets={sockets} leaked={leaked} redrew={bool(gui_redrew)} "
             f"exit={exited and exited.get('gui_exit_status')} refocus={bool(refocus)} focus_after={s.status().get('app_focus')}")
    finally:
        rc = s.close()
        case(res, "R1c", rc == 0, "launcher exits 0 on SIGTERM after the session", f"rc={rc}")


def r2_no_leave(ctx, res):
    s = Session(ctx, "R2-no-leave", direct=True, send_leave=False)
    try:
        s.ready() and s.to_apps(True) and s.focus_app("gf-text", True)
        launch_gui(s, True)
        s.comp.wait(lambda c: len(c.clients) > 1 and c.focus is c.clients[-1], 10)
        s.raw(ENTER, 0)
        s.wl(ENTER, 0)             # to the GUI; no leave was sent to the launcher
        s.wl(BACK, 1)
        s.wait(lambda st: st.get("gui_running") == "0", 5)
        s.wl(BACK, 0)
        s.comp.wait(lambda c: c.focus is not None and c.focus.index == 0, 3)
        for _ in range(12):
            if s.status().get("app_focus") == "system":
                break
            s.wl(UP, 1); s.wl(UP, 0); time.sleep(0.1)
        s.wl(ENTER, 1); s.wl(ENTER, 0)
        st = s.wait(lambda st: st.get("panel") == "system", 2) or s.status()
        case(res, "R2", st.get("panel") == "system",
             "[DEFECT-F1] compositor without wl_keyboard.leave: first Enter after the app closes opens System",
             f"panel={st.get('panel')} app_focus={st.get('app_focus')}")
    finally:
        s.close()


def r3_outside_gui(ctx, res):
    s = Session(ctx, "R3-outside-gui", direct=True)
    try:
        s.ready()
        doc = os.path.join(s.dir, "doc.txt")
        with open(doc, "w") as f:
            f.write("outside GUI\n")
        env = {"PATH": "/usr/bin:/bin", "WAYLAND_DISPLAY": s.wl_path, "HOME": s.dir}
        p = subprocess.Popen([ctx["textview"], doc], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                             start_new_session=True)
        s.outside.append(p)
        focused = s.comp.wait(lambda c: len(c.clients) > 1 and c.focus is c.clients[-1], 10)
        # The user presses Back to close the foreground app. Physically the kernel
        # queues the evdev record for every reader at once, so the raw record is in
        # the launcher's fd before the compositor forwards the key to the app.
        s.raw(BACK, 1)
        s.wl(BACK, 1)
        s.raw(BACK, 0)
        time.sleep(1.0)
        gui_gone = p.poll() is not None
        launcher_alive = s.proc.poll() is None
        case(res, "R3", focused and gui_gone and launcher_alive,
             "[DEFECT-F3] raw input must not act on the launcher while another app has keyboard focus",
             f"gui_exited={gui_gone} launcher_running={launcher_alive} launcher_rc={s.proc.returncode}")
    finally:
        s.close()


def r4_start_failure(ctx, res):
    s = Session(ctx, "R4-start-failure", direct=True)
    try:
        s.ready() and s.to_apps(True) and s.focus_app("gf-fail", True)
        st = launch_gui(s, True)
        st = s.wait(lambda st: st.get("gui_has_exit_status") == "1", 5)
        s.raw(ENTER, 0)
        s.wl(ENTER, 0)             # launcher still focused: release clears the launch key
        f0 = s.status().get("app_focus")
        s.wl(UP, 1); s.wl(UP, 0)
        moved = s.wait(lambda x: x.get("app_focus") != f0, 3)
        time.sleep(0.3)
        final = s.status()
        case(res, "R4", st and st.get("gui_exit_status") == "3" and "code 3" in st.get("notice", "")
             and moved and final.get("app_focus") == "gf-cli" and s.proc.poll() is None,
             "app that cannot start: exit 3 reported, launcher keeps focus and Up acts once",
             f"notice={final.get('notice')!r} direct_active={final.get('direct_input_active')}")
    finally:
        s.close()


def r5_repeated(ctx, res):
    s = Session(ctx, "R5-repeated-wayland", direct=False)
    ok, notes, pids = True, [], []
    try:
        ok &= bool(s.ready() and s.to_apps(False) and s.focus_app("gf-text", False))
        time.sleep(0.3)
        fds0 = s.launcher_fds()   # sampled idle; growth (not shrinkage) is a leak
        for i in range(3):
            n_clients = s.comp.call(lambda c: len(c.clients))
            s.wl(ENTER, 1)
            m = s.comp.wait(lambda c: len(c.clients) > n_clients and c.clients[-1].mapped_surface is not None
                            and c.focus is c.clients[-1], 10)
            s.wl(ENTER, 0)
            gui = s.comp.call(lambda c: c.clients[-1])
            pids.append(gui.pid)
            s.wl(BACK, 1)
            e = s.wait(lambda st: st.get("gui_running") == "0" and st.get("gui_exit_status") == "0", 5)
            s.wl(BACK, 0)
            r = s.comp.wait(lambda c: c.focus is not None and c.focus.index == 0, 3)
            ok &= bool(m and e and r)
            notes.append(f"run{i}: mapped={bool(m)} exit0={bool(e)} refocus={bool(r)}")
        time.sleep(0.3)
        fds1 = s.launcher_fds()
        gone = not any(alive(p) for p in pids if p)
        case(res, "R5", ok and fds1 <= fds0 and gone,
             "Wayland-only session: three GUI launches map, close with Back and return focus; no fd or process leak",
             "; ".join(notes) + f"; launcher_fds {fds0}->{fds1}")
    finally:
        s.close()


def r6_never_focus(ctx, res):
    s = Session(ctx, "R6-never-focus", direct=False, focus_on_map=False)
    try:
        s.ready() and s.to_apps(False) and s.focus_app("gf-text", False)
        s.wl(ENTER, 1); s.wl(ENTER, 0)
        mapped = s.comp.wait(lambda c: len(c.clients) > 1 and c.clients[-1].mapped_surface is not None, 10)
        s.wl(BACK, 1); s.wl(BACK, 0)  # launcher still focused
        cancelled = s.wait(lambda st: st.get("gui_running") == "0", 3)
        case(res, "R6", mapped and cancelled and s.proc.poll() is None,
             "[DEFECT-F2] app maps but never gets focus: Back on the launcher cancels it",
             f"mapped={bool(mapped)} gui_running={s.status().get('gui_running')}")
    finally:
        s.close()


def r7_cli(ctx, res):
    s = Session(ctx, "R7-cli-direct", direct=True)
    try:
        s.ready() and s.to_apps(True) and s.focus_app("gf-cli", True)
        s.press(ENTER, True)
        st = s.wait(lambda st: st.get("panel") == "terminal", 3) or s.status()
        case(res, "R7", st.get("direct_input_active") == "1" and st.get("direct_gui_handoff") == "0"
             and st.get("gui_running") == "0",
             "CLI package from direct mode runs in the terminal and keeps raw input",
             f"panel={st.get('panel')} direct_active={st.get('direct_input_active')}")
    finally:
        s.close()


def r8_disconnect(ctx, res):
    s = Session(ctx, "R8-disconnect-at-handoff", direct=True)
    try:
        s.ready() and s.to_apps(True) and s.focus_app("gf-text", True)
        fds0 = s.launcher_fds()
        s.raw(ENTER, 1)
        os.close(s.raw_fd)
        s.raw_fd = None            # writer gone: reader sees EOF in the same drain
        st = s.wait(lambda st: st.get("gui_running") == "1", 5)
        time.sleep(0.5)
        fds1 = s.launcher_fds()
        mapped = s.comp.wait(lambda c: len(c.clients) > 1 and c.focus is c.clients[-1], 10)
        case(res, "R8", st and st.get("direct_input_active") == "0" and mapped and fds1 <= fds0 + 1,
             "raw device disconnects in the handoff batch: GUI starts, reader closed, no descriptor leak",
             f"launcher_fds {fds0}->{fds1} (+1 expected: app output pipe)")
    finally:
        s.close()


def q1_cancel_slow_start(ctx, res):
    """[DEFECT-G1] Back during a slow start: after the launcher reports the app closed,
    no window from that app may appear later."""
    s = Session(ctx, "Q1-cancel-slow-start", direct=False)
    try:
        s.ready() and s.to_apps(False) and s.focus_app("gf-slowstart", False)
        s.wl(ENTER, 1); s.wl(ENTER, 0)
        s.wait(lambda st: st.get("gui_running") == "1", 5)
        time.sleep(0.2)
        s.wl(BACK, 1); s.wl(BACK, 0)              # launcher still focused: cancel
        closed = s.wait(lambda st: st.get("gui_running") == "0", 3)
        notice = (closed or {}).get("notice", "")
        late = s.comp.wait(lambda c: len(c.clients) > 1 and c.clients[-1].mapped_surface is not None, 3.5)
        stole = s.comp.call(lambda c: c.focus is not None and c.focus.index != 0)
        case(res, "Q1", closed is not None and not late,
             "[DEFECT-G1] cancelled slow-starting app never maps a window afterwards",
             f"launcher_notice={notice!r} late_window={bool(late)} took_focus={stole}")
    finally:
        s.close()


def q2_focus_during_cancel(ctx, res):
    """A hung app (SIGTERM blocked) maps without focus; Back on the launcher starts the
    cancellation; the app then takes focus while the 500 ms SIGKILL deadline runs."""
    s = Session(ctx, "Q2-focus-during-cancel", direct=False, focus_on_map=False)
    try:
        s.ready() and s.to_apps(False) and s.focus_app("gf-stubborn", False)
        s.wl(ENTER, 1); s.wl(ENTER, 0)
        mapped = s.comp.wait(lambda c: len(c.clients) > 1 and c.clients[-1].mapped_surface is not None, 10)
        t0 = time.monotonic()
        s.wl(BACK, 1)                                        # launcher still focused: cancel (SIGTERM pending)
        time.sleep(0.1)
        took = s.comp.call(lambda c: c.focus_to(c.clients[-1]) is not False and c.focus is c.clients[-1])
        s.wl(BACK, 0)                                        # release goes to the app
        gone = s.wait(lambda st: st.get("gui_running") == "0", 3)
        t_gone = time.monotonic() - t0
        back = s.comp.wait(lambda c: c.focus is not None and c.focus.index == 0, 3)
        st = s.status()
        f0 = st.get("app_focus")
        s.wl(UP, 1); s.wl(UP, 0)
        moved = s.wait(lambda x: x.get("app_focus") != f0, 2)
        time.sleep(0.3)
        after = s.status().get("app_focus")
        case(res, "Q2", mapped and took and gone and 0.45 <= t_gone <= 1.2 and st.get("gui_exit_status") == "137"
             and back and moved and after == "gf-slowstart",
             "hung app takes focus during cancellation: SIGKILL after ~500 ms, focus returns, next key acts once",
             f"took_focus={took} ended_after={t_gone:.2f}s status={st.get('gui_exit_status')} "
             f"notice={st.get('notice')!r} focus_after={after}")
    finally:
        s.close()


def q3_rapid_relaunch(ctx, res):
    """[DEFECT-G2] Back closes the app; Enter sent right after focus returns must relaunch."""
    s = Session(ctx, "Q3-rapid-relaunch", direct=False)
    attempts, dropped = 6, 0
    try:
        s.ready() and s.to_apps(False) and s.focus_app("gf-text", False)
        s.wl(ENTER, 1)
        s.comp.wait(lambda c: len(c.clients) > 1 and c.focus is c.clients[-1], 10)
        s.wl(ENTER, 0)
        for i in range(attempts):
            n = s.comp.call(lambda c: len(c.clients))
            s.wl(BACK, 1); s.wl(BACK, 0)          # app exits on Back press
            s.comp.wait(lambda c: c.focus is not None and c.focus.index == 0, 3)
            s.wl(ENTER, 1); s.wl(ENTER, 0)        # immediate relaunch press
            ok = s.comp.wait(lambda c: len(c.clients) > n and c.focus is c.clients[-1], 3)
            if not ok:
                dropped += 1
                s.wl(ENTER, 1); s.wl(ENTER, 0)    # second press so the next round can continue
                s.comp.wait(lambda c: len(c.clients) > n and c.focus is c.clients[-1], 3)
        case(res, "Q3", dropped == 0,
             "[DEFECT-G2] Enter pressed right after an app closes relaunches it (no dropped press)",
             f"dropped {dropped}/{attempts}")
    finally:
        s.close()


def run_all(launcher, textview, stage, sandbox, env, logdir):
    os.makedirs(logdir, exist_ok=True)
    ctx = {"launcher": launcher, "textview": textview, "stage": stage, "sandbox": sandbox, "env": env,
           "logdir": logdir}
    res = []
    for fn in (r1_happy, r2_no_leave, r3_outside_gui, r4_start_failure, r5_repeated, r6_never_focus,
               r7_cli, r8_disconnect, q1_cancel_slow_start, q2_focus_during_cancel, q3_rapid_relaunch):
        try:
            fn(ctx, res)
        except Exception as e:  # never pass on a harness error
            import traceback
            tb = traceback.format_exc()
            with open(os.path.join(logdir, fn.__name__ + "-exception.txt"), "w") as f:
                f.write(tb)
            case(res, fn.__name__, False, f"harness exception {type(e).__name__}: {e}",
                 tb.strip().splitlines()[-3].strip())
    return res
