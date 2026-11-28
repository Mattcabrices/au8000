"""Multi-client fake compositor with keyboard focus, for GUI handoff tests.

Built on tools/tests/wayland/wlfake.py by import (that file is not modified):
each accepted connection gets its own FakeCompositor protocol state. This
module adds what a single-client fake cannot show:

  * several clients (the launcher and a separately started GUI app);
  * keyboard focus: a newly mapped surface takes focus; the previous holder
    gets wl_keyboard.leave and the new one wl_keyboard.enter (with an empty
    or chosen pressed-keys array); when the focused client disconnects, focus
    returns to the most recent remaining mapped client with an enter event;
  * keys are delivered only to the focused client, like a real compositor;
  * policies to emulate less standard compositors: no leave events, no focus
    change on map, and holding new connections (so a child cannot map yet).

All work happens on one thread; tests submit calls with call().
"""
import os
import queue
import select
import socket
import struct
import tempfile
import threading
import time

from wlfake import FakeCompositor, u32, warr

GLOBALS = [("wl_compositor", 4), ("wl_shm", 1), ("xdg_wm_base", 1), ("wl_seat", 5)]


class Client(FakeCompositor):
    """Protocol state for one already-accepted connection."""

    def __init__(self, conn, index, log):
        scratch = tempfile.mkdtemp(prefix="au8000-gf-c-")
        super().__init__(os.path.join(scratch, "unused"), GLOBALS, seat_caps=2, log=log)
        self.listener.close()
        os.unlink(os.path.join(scratch, "unused"))
        os.rmdir(scratch)
        self.conn = conn
        self.index = index
        self.mapped_surface = None
        self.pid = None
        try:
            creds = conn.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize("3i"))
            self.pid = struct.unpack("3i", creds)[0]
        except OSError:
            pass

    def rq_wl_surface_commit(self, obj):
        before = len(self.frames)
        super().rq_wl_surface_commit(obj)
        if len(self.frames) > before and self.mapped_surface is None:
            self.mapped_surface = obj

    def shutdown(self):
        self.close()
        for p in self.pools.values():
            p[0].close()
        self.pools.clear()
        for f in self.fds:
            os.close(f)
        self.fds.clear()


class FocusCompositor(threading.Thread):
    def __init__(self, path, send_leave=True, focus_on_map=True):
        super().__init__(daemon=True)
        self.path = path
        self.listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.listener.bind(path)
        self.listener.listen(8)
        self.send_leave = send_leave
        self.focus_on_map = focus_on_map
        self.hold_new = False
        self.clients = []          # all clients ever accepted
        self.focus = None
        self.focus_history = []    # mapped clients, most recent last
        self.log = []
        self.events = []           # (t, text) focus/key trace
        self.calls = queue.Queue()
        self.stop_flag = False
        self.serial = 1000

    # ---------------------------------------------------------------- focus
    def _trace(self, text):
        self.events.append((round(time.monotonic(), 4), text))

    def _next_serial(self):
        self.serial += 1
        return self.serial

    def _send_enter(self, c, keys=()):
        if c and c.keyboards and c.mapped_surface and not c.closed:
            data = b"".join(u32(k) for k in keys)
            c.event(c.keyboards[0], 1, u32(self._next_serial()) + u32(c.mapped_surface) + warr(data))
            self._trace(f"enter client={c.index} keys={list(keys)}")

    def _send_leave(self, c):
        if c and c.keyboards and c.mapped_surface and not c.closed and self.send_leave:
            c.event(c.keyboards[0], 2, u32(self._next_serial()) + u32(c.mapped_surface))
            self._trace(f"leave client={c.index}")

    def focus_to(self, c, keys=()):
        if c is self.focus:
            return
        if c is not None and (c.closed or c.mapped_surface is None):
            self._trace(f"focus_to client={c.index} refused (closed or unmapped)")
            return False          # a real compositor cannot focus a gone/unmapped surface
        if self.focus is not None:
            self._send_leave(self.focus)
        self.focus = c
        if c is not None:
            self._send_enter(c, keys)

    def key(self, key, state):
        """Deliver a key to the focused client only (returns its index or None)."""
        c = self.focus
        if c is None or c.closed or not c.keyboards:
            self._trace(f"key {key}/{state} dropped (no focus)")
            return None
        c.send_raw(c.key_message(key, state))
        self._trace(f"key {key}/{state} -> client={c.index}")
        return c.index

    # ----------------------------------------------------------------- loop
    def run(self):
        while not self.stop_flag:
            conns = [c.conn for c in self.clients if not c.closed and c.conn is not None]
            watch = conns + ([] if self.hold_new else [self.listener])
            try:
                r, _, _ = select.select(watch, [], [], 0.01)
            except (OSError, ValueError):
                r = []
            if self.listener in r:
                conn, _ = self.listener.accept()
                c = Client(conn, len(self.clients), self.log)
                self.clients.append(c)
                self._trace(f"connect client={c.index} pid={c.pid}")
            for c in list(self.clients):
                if c.closed or c.conn is None:
                    continue
                was_mapped = c.mapped_surface is not None
                if c.conn in r:
                    c.pump(0)
                if not was_mapped and c.mapped_surface is not None:
                    self._trace(f"map client={c.index}")
                    self.focus_history.append(c)
                    if self.focus_on_map or self.focus is None:
                        self.focus_to(c)
                if c.closed:
                    self._trace(f"disconnect client={c.index}")
                    if c in self.focus_history:
                        self.focus_history.remove(c)
                    if self.focus is c:
                        self.focus = None
                        if self.focus_history:
                            self.focus_to(self.focus_history[-1])
            while not self.calls.empty():
                fn, box = self.calls.get()
                try:
                    box.append(fn(self))
                except Exception as e:
                    box.append(e)

    def call(self, fn, timeout=5.0):
        box = []
        self.calls.put((fn, box))
        end = time.monotonic() + timeout
        while not box and time.monotonic() < end:
            time.sleep(0.005)
        if not box:
            raise TimeoutError("compositor call timed out")
        if isinstance(box[0], Exception):
            raise box[0]
        return box[0]

    def wait(self, pred, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self.call(lambda s: pred(s)):
                return True
            time.sleep(0.02)
        return False

    def stop(self):
        self.stop_flag = True
        self.join(3)
        for c in self.clients:
            c.shutdown()
        self.listener.close()
