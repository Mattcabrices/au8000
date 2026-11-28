"""Minimal fake Wayland compositor for testing tools/tvui-prototype.c.

Only what the AU8000 client uses is implemented: wl_display, wl_registry,
wl_compositor, wl_shm (+pool/buffer, with the pool mmapped so buffer contents
can be checksummed), wl_shell/wl_shell_surface, xdg_wm_base/xdg_surface/
xdg_toplevel, wl_seat/wl_keyboard and an opaque tizen_policy. Every request is
decoded against a signature table; length mismatches, unknown objects or
opcodes, reused ids and the protocol rules below are recorded as violations.

Rules enforced like a real compositor (violation + wl_display.error):
  * bind: unknown name, wrong interface, version 0 or above the advertised one
  * xdg_surface: a buffer committed before the first ack_configure
Rules recorded as violations only (they are client bugs, not wire errors):
  * ack_configure / pong serial that was never sent
  * re-attaching a buffer the compositor still holds (not released)
  * pixels of a held buffer changing while it is held
"""
import hashlib
import mmap
import os
import select
import socket
import struct
import time

ARGB8888, XRGB8888 = 0, 1
FOCUS = 0xFFF5A623


def u32(v):
    return struct.pack("<I", v & 0xFFFFFFFF)


def i32(v):
    return struct.pack("<i", v)


def wstr(s):
    b = s.encode() + b"\0"
    return u32(len(b)) + b + b"\0" * (-len(b) % 4)


def warr(b):
    return u32(len(b)) + b + b"\0" * (-len(b) % 4)


def msg(obj, op, payload=b""):
    return u32(obj) + u32(((8 + len(payload)) << 16) | op) + payload


# (interface, opcode) -> (name, signature). n:iface = new_id, N = new_id typed
# by the preceding bind string, u/i uint/int, s string, o object (0 allowed),
# h fd, a array.
REQUESTS = {
    ("wl_display", 0): ("sync", "n:wl_callback"),
    ("wl_display", 1): ("get_registry", "n:wl_registry"),
    ("wl_registry", 0): ("bind", "u s u N"),
    ("wl_compositor", 0): ("create_surface", "n:wl_surface"),
    ("wl_compositor", 1): ("create_region", "n:wl_region"),
    ("wl_shm", 0): ("create_pool", "n:wl_shm_pool h i"),
    ("wl_shm_pool", 0): ("create_buffer", "n:wl_buffer i i i i u"),
    ("wl_shm_pool", 1): ("destroy", ""),
    ("wl_shm_pool", 2): ("resize", "i"),
    ("wl_buffer", 0): ("destroy", ""),
    ("wl_surface", 0): ("destroy", ""),
    ("wl_surface", 1): ("attach", "o i i"),
    ("wl_surface", 2): ("damage", "i i i i"),
    ("wl_surface", 3): ("frame", "n:wl_callback"),
    ("wl_surface", 4): ("set_opaque_region", "o"),
    ("wl_surface", 5): ("set_input_region", "o"),
    ("wl_surface", 6): ("commit", ""),
    ("wl_shell", 0): ("get_shell_surface", "n:wl_shell_surface o"),
    ("wl_shell_surface", 0): ("pong", "u"),
    ("wl_shell_surface", 3): ("set_toplevel", ""),
    ("wl_shell_surface", 5): ("set_fullscreen", "u u o"),
    ("wl_shell_surface", 8): ("set_title", "s"),
    ("wl_shell_surface", 9): ("set_class", "s"),
    ("xdg_wm_base", 0): ("destroy", ""),
    ("xdg_wm_base", 1): ("create_positioner", "n:xdg_positioner"),
    ("xdg_wm_base", 2): ("get_xdg_surface", "n:xdg_surface o"),
    ("xdg_wm_base", 3): ("pong", "u"),
    ("xdg_surface", 0): ("destroy", ""),
    ("xdg_surface", 1): ("get_toplevel", "n:xdg_toplevel"),
    ("xdg_surface", 3): ("set_window_geometry", "i i i i"),
    ("xdg_surface", 4): ("ack_configure", "u"),
    ("xdg_toplevel", 0): ("destroy", ""),
    ("xdg_toplevel", 2): ("set_title", "s"),
    ("xdg_toplevel", 3): ("set_app_id", "s"),
    ("xdg_toplevel", 9): ("set_maximized", ""),
    ("xdg_toplevel", 11): ("set_fullscreen", "o"),
    ("xdg_toplevel", 12): ("unset_fullscreen", ""),
    ("wl_seat", 0): ("get_pointer", "n:wl_pointer"),
    ("wl_seat", 1): ("get_keyboard", "n:wl_keyboard"),
    ("wl_seat", 2): ("get_touch", "n:wl_touch"),
    ("wl_keyboard", 0): ("release", ""),
}
OPAQUE = {"tizen_policy"}  # requests accepted by length only


class ProtocolViolation(Exception):
    pass


class FakeCompositor:
    def __init__(self, sock_path, globals_spec, seat_caps=2, auto_configure=True, release="auto", log=None):
        self.path = sock_path
        self.listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.listener.bind(sock_path)
        self.listener.listen(1)
        self.conn = None
        self.globals = {}  # name -> (interface, version)
        for n, (iface, ver) in enumerate(globals_spec, start=1):
            self.globals[n] = (iface, ver)
        self.seat_caps = seat_caps
        self.auto_configure = auto_configure
        self.release_mode = release  # "auto" | "withhold"
        self.objects = {1: "wl_display"}
        self.versions = {}
        self.rx = b""
        self.fds = []
        self.serial = 100
        self.log = log if log is not None else []
        self.violations = []
        self.errors_sent = []
        self.closed = False
        self.eof = False
        # protocol state
        self.pools = {}      # id -> [mmap, size]
        self.buffers = {}    # id -> dict(pool, offset, w, h, stride, fmt)
        self.held = {}       # buffer id -> sha256 at commit, while not released
        self.pending_attach = {}
        self.surface_role = {}
        self.xdg_surfaces = {}  # xdg_surface id -> dict(surface, configured_serials, acked)
        self.configure_serials = set()
        self.ping_serials = set()
        self.pongs = []
        self.acks = []
        self.frames = []     # dict(buffer, sha, focus_tile, t)
        self.attaches = []
        self.keyboards = []
        self.toplevels = []
        self.shell_surfaces = []
        self.wm_base = None
        self.last_committed = None

    # ------------------------------------------------------------ transport
    def accept(self, timeout):
        r, _, _ = select.select([self.listener], [], [], timeout)
        if not r:
            return False
        self.conn, _ = self.listener.accept()
        return True

    def send_raw(self, data, fds=(), chunk=None, gap=0.0):
        if self.closed or self.conn is None:
            return
        try:
            if fds:
                self.conn.sendmsg([data], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack(f"{len(fds)}i", *fds))])
            elif chunk:
                for i in range(0, len(data), chunk):
                    self.conn.sendall(data[i:i + chunk])
                    if gap:
                        time.sleep(gap)
            else:
                self.conn.sendall(data)
        except (BrokenPipeError, ConnectionResetError):
            self.closed = True

    def event(self, obj, op, payload=b"", fds=(), **kw):
        self.log.append({"dir": "event", "obj": obj, "iface": self.objects.get(obj), "op": op, "len": 8 + len(payload)})
        self.send_raw(msg(obj, op, payload), fds, **kw)

    def close(self):
        if self.conn and not self.closed:
            try:
                self.conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            self.conn.close()
        self.closed = True

    def shutdown(self):
        self.close()
        self.listener.close()
        for p in self.pools.values():
            p[0].close()
        self.pools.clear()
        for f in self.fds:
            os.close(f)
        self.fds.clear()

    def pump(self, timeout=0.05):
        """Read whatever arrives within timeout and dispatch complete requests."""
        if self.closed or self.conn is None:
            time.sleep(timeout)
            return
        r, _, _ = select.select([self.conn], [], [], timeout)
        if not r:
            return
        try:
            data, anc, _, _ = self.conn.recvmsg(65536, socket.CMSG_SPACE(32 * 4))
        except ConnectionResetError:
            data, anc = b"", []
        if not data:
            self.eof = True
            self.closed = True
            return
        for level, kind, cdata in anc:
            if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
                n = len(cdata) // 4
                self.fds.extend(struct.unpack(f"{n}i", cdata[:n * 4]))
        self.rx += data
        while len(self.rx) >= 8:
            obj, word = struct.unpack_from("<II", self.rx)
            size, op = word >> 16, word & 0xFFFF
            if size < 8 or size % 4:
                self.violation(f"request with invalid size {size}")
                self.rx = b""
                return
            if len(self.rx) < size:
                break
            body, self.rx = self.rx[8:size], self.rx[size:]
            self.dispatch(obj, op, body)

    def wait(self, pred, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if pred():
                return True
            self.pump(0.02)
        return pred()

    def violation(self, text, error=None):
        self.violations.append(text)
        self.log.append({"dir": "violation", "text": text})
        if error:
            obj, code = error
            self.errors_sent.append((obj, code, text))
            self.event(1, 0, u32(obj) + u32(code) + wstr(text))

    # ------------------------------------------------------------- decoding
    def decode(self, sig, body, iface_hint=None):
        args, pos = [], 0
        bound_iface = None
        for t in sig.split():
            if t == "h":
                if not self.fds:
                    raise ProtocolViolation("fd argument without SCM_RIGHTS fd")
                args.append(self.fds.pop(0))
                continue
            if pos + 4 > len(body):
                raise ProtocolViolation("request shorter than its signature")
            v = struct.unpack_from("<I", body, pos)[0]
            pos += 4
            if t in ("u", "o") or t.startswith("n:") or t == "N":
                args.append(v)
                if t == "N":
                    args.append(bound_iface)
            elif t == "i":
                args.append(struct.unpack("<i", struct.pack("<I", v))[0])
            elif t == "s":
                end = pos + ((v + 3) & ~3)
                if v == 0 or end > len(body) or body[pos + v - 1] != 0:
                    raise ProtocolViolation("bad string argument")
                s = body[pos:pos + v - 1].decode("utf-8", "replace")
                args.append(s)
                bound_iface = s
                pos = end
            elif t == "a":
                end = pos + ((v + 3) & ~3)
                args.append(body[pos:pos + v])
                pos = end
        if pos != len(body):
            raise ProtocolViolation(f"{len(body) - pos} trailing bytes after arguments")
        return args

    def new_object(self, oid, iface):
        if oid == 0 or oid in self.objects or oid >= 0xFF000000:
            self.violation(f"new_id {oid} invalid or already in use", error=(1, 0))
            return False
        self.objects[oid] = iface
        return True

    def dispatch(self, obj, op, body):
        iface = self.objects.get(obj)
        entry = {"dir": "request", "obj": obj, "iface": iface, "op": op}
        self.log.append(entry)
        if iface is None:
            self.violation(f"request on unknown object {obj} opcode {op}", error=(1, 0))
            return
        if iface in OPAQUE:
            entry["name"] = f"opaque#{op}"
            return
        spec = REQUESTS.get((iface, op))
        if spec is None:
            self.violation(f"unknown request {iface}#{op}", error=(1, 1))
            return
        name, sig = spec
        entry["name"] = name
        try:
            args = self.decode(sig, body)
        except ProtocolViolation as e:
            self.violation(f"{iface}.{name}: {e}", error=(1, 1))
            return
        entry["args"] = [a if isinstance(a, (int, str)) else repr(a) for a in args]
        getattr(self, f"rq_{iface}_{name}", self.rq_default)(obj, *args)

    def rq_default(self, obj, *args):
        pass

    # ------------------------------------------------------------- requests
    def rq_wl_display_sync(self, obj, cb):
        if self.new_object(cb, "wl_callback"):
            self.serial += 1
            self.event(cb, 0, u32(self.serial))
            self.event(1, 1, u32(cb))
            del self.objects[cb]

    def rq_wl_display_get_registry(self, obj, reg):
        if self.new_object(reg, "wl_registry"):
            for name, (iface, ver) in self.globals.items():
                self.event(reg, 0, u32(name) + wstr(iface) + u32(ver))

    def rq_wl_registry_bind(self, obj, name, iface, ver, new_id, _typed):
        g = self.globals.get(name)
        if g is None or g[0] != iface:
            self.violation(f"bind of unknown global {name} ({iface})", error=(obj, 0))
            return
        if ver == 0 or ver > g[1]:
            self.violation(f"bind {iface} version {ver} > advertised {g[1]}", error=(obj, 0))
            return
        if not self.new_object(new_id, iface):
            return
        self.versions[new_id] = ver
        if iface == "wl_shm":
            self.event(new_id, 0, u32(ARGB8888))
            self.event(new_id, 0, u32(XRGB8888))
        elif iface == "wl_seat":
            self.event(new_id, 0, u32(self.seat_caps))
        elif iface == "xdg_wm_base":
            self.wm_base = new_id

    def rq_wl_compositor_create_surface(self, obj, sid):
        self.new_object(sid, "wl_surface")

    def rq_wl_shm_create_pool(self, obj, pid, fd, size):
        if not self.new_object(pid, "wl_shm_pool"):
            os.close(fd)
            return
        try:
            mm = mmap.mmap(fd, size, mmap.MAP_SHARED, mmap.PROT_READ)
        except (OSError, ValueError) as e:
            self.violation(f"pool mmap failed: {e}", error=(obj, 2))
            os.close(fd)
            return
        os.close(fd)
        self.pools[pid] = [mm, size]

    def rq_wl_shm_pool_create_buffer(self, obj, bid, offset, w, h, stride, fmt):
        if not self.new_object(bid, "wl_buffer"):
            return
        size = self.pools[obj][1]
        if fmt not in (ARGB8888, XRGB8888) or w <= 0 or h <= 0 or stride < w * 4 or offset < 0 \
                or offset + stride * h > size:
            self.violation(f"invalid buffer {bid}: offset={offset} {w}x{h} stride={stride} fmt={fmt} pool={size}",
                           error=(obj, 2))
        self.buffers[bid] = {"pool": obj, "offset": offset, "w": w, "h": h, "stride": stride, "fmt": fmt}

    def rq_wl_shell_get_shell_surface(self, obj, ssid, surface):
        if self.new_object(ssid, "wl_shell_surface"):
            self.surface_role[surface] = "wl_shell"
            self.shell_surfaces.append(ssid)

    def rq_wl_shell_surface_pong(self, obj, serial):
        self.pongs.append((obj, serial))
        if serial not in self.ping_serials:
            self.violation(f"wl_shell_surface.pong with unknown serial {serial}")

    def rq_xdg_wm_base_get_xdg_surface(self, obj, xid, surface):
        if self.new_object(xid, "xdg_surface"):
            self.surface_role[surface] = "xdg"
            self.xdg_surfaces[xid] = {"surface": surface, "acked": None, "initial_commit": False}

    def rq_xdg_wm_base_pong(self, obj, serial):
        self.pongs.append((obj, serial))
        if serial not in self.ping_serials:
            self.violation(f"xdg_wm_base.pong with unknown serial {serial}")

    def rq_xdg_surface_get_toplevel(self, obj, tid):
        if self.new_object(tid, "xdg_toplevel"):
            self.toplevels.append(tid)
            self.xdg_surfaces[obj]["toplevel"] = tid

    def rq_xdg_surface_ack_configure(self, obj, serial):
        self.acks.append((obj, serial))
        if serial not in self.configure_serials:
            self.violation(f"ack_configure with unknown serial {serial}")
        self.xdg_surfaces[obj]["acked"] = serial

    def rq_wl_seat_get_keyboard(self, obj, kid):
        if self.new_object(kid, "wl_keyboard"):
            self.keyboards.append(kid)

    def rq_wl_surface_attach(self, obj, bid, x, y):
        self.pending_attach[obj] = bid
        self.attaches.append((obj, bid, time.monotonic()))
        if bid and bid in self.held:
            self.violation(f"buffer {bid} re-attached while still held by the compositor")

    def buffer_bytes(self, bid):
        b = self.buffers[bid]
        mm = self.pools[b["pool"]][0]
        return mm[b["offset"]:b["offset"] + b["stride"] * b["h"]]

    def buffer_sha(self, bid):
        return hashlib.sha256(self.buffer_bytes(bid)).hexdigest()

    def pixel(self, bid, x, y):
        b = self.buffers[bid]
        mm = self.pools[b["pool"]][0]
        return struct.unpack_from("<I", mm, b["offset"] + y * b["stride"] + x * 4)[0]

    def focused_tile(self, bid):
        """Overview tile whose interior shows the focus colour, or None."""
        hits = [k for k in range(4) if self.pixel(bid, 190 + k * 400, 700) == FOCUS]
        return hits[0] if len(hits) == 1 else None

    def check_held_unchanged(self):
        for bid, sha in self.held.items():
            if self.buffer_sha(bid) != sha:
                self.violation(f"buffer {bid} pixels changed while held by the compositor")
                self.held[bid] = self.buffer_sha(bid)

    def rq_wl_surface_commit(self, obj):
        bid = self.pending_attach.pop(obj, None)
        role = self.surface_role.get(obj)
        if role == "xdg":
            xs = next((x for x in self.xdg_surfaces.values() if x["surface"] == obj), None)
            if xs is not None:
                if bid and xs["acked"] is None:
                    self.violation("buffer committed before the first ack_configure", error=(self.wm_base or 1, 3))
                    return
                if not xs["initial_commit"]:
                    xs["initial_commit"] = True
                    if bid:
                        self.violation("initial xdg commit carried a buffer", error=(self.wm_base or 1, 3))
                        return
                    if self.auto_configure:
                        self.send_configure(xs)
        self.check_held_unchanged()
        if bid:
            sha = self.buffer_sha(bid)
            self.frames.append({"buffer": bid, "sha": sha, "focus": self.focused_tile(bid), "t": time.monotonic()})
            self.log.append({"dir": "frame", "buffer": bid, "sha256": sha[:16], "focus": self.frames[-1]["focus"]})
            self.held[bid] = sha
            prev, self.last_committed = self.last_committed, bid
            if self.release_mode == "auto" and prev and prev != bid:
                self.release(prev)

    # --------------------------------------------------------------- events
    def next_serial(self):
        self.serial += 1
        return self.serial

    def send_configure(self, xs=None, **kw):
        xs = xs or next(iter(self.xdg_surfaces.values()))
        xid = next(k for k, v in self.xdg_surfaces.items() if v is xs)
        serial = self.next_serial()
        self.configure_serials.add(serial)
        if xs.get("toplevel"):
            self.event(xs["toplevel"], 0, i32(0) + i32(0) + warr(b""), **kw)
        self.event(xid, 0, u32(serial), **kw)
        return serial

    def configure_message(self):
        """Bytes of a configure pair (for multi-message / fragmentation tests)."""
        xid, xs = next(iter(self.xdg_surfaces.items()))
        serial = self.next_serial()
        self.configure_serials.add(serial)
        data = msg(xs["toplevel"], 0, i32(0) + i32(0) + warr(b"")) + msg(xid, 0, u32(serial))
        return serial, data

    def ping_message(self, target=None):
        serial = self.next_serial()
        self.ping_serials.add(serial)
        if target is None:
            target = self.wm_base if self.wm_base else self.shell_surfaces[0]
        return serial, msg(target, 0, u32(serial))

    def release(self, bid):
        self.held.pop(bid, None)
        self.event(bid, 0)

    def key_message(self, key, state=1):
        return msg(self.keyboards[0], 3, u32(self.next_serial()) + u32(0) + u32(key) + u32(state))

    def key(self, key, state=1):
        self.send_raw(self.key_message(key, state))
