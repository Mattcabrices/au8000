#!/usr/bin/env python3
"""Generate synthetic old-kernel evdev fixtures for the AU8000 decoder tests.

The records use the Linux 4.1 ARM32 `struct input_event` wire layout:
    u32 sec, u32 usec, u16 type, u16 code, s32 value  (16 bytes, little-endian)

They are synthetic, not captured hardware events. The key codes come from the
UI's existing keymap (LEFT 105, RIGHT 106, ENTER 28, HOMEPAGE 172, POWER 116,
BACK 158), which the Wayland path already receives from the compositor. Real
remote presses remain unverified until observed with evdev-input-demo.

Run: python3 tools/platform-port/make-evdev-fixtures.py
"""
import os
import struct

EV_SYN, EV_KEY, EV_MSC = 0, 1, 4
MSC_SCAN = 4


def rec(sec, usec, typ, code, value):
    return struct.pack("<IIHHi", sec, usec, typ, code, value)


def key(usec, code, value):
    return rec(1000, usec, EV_KEY, code, value) + rec(1000, usec + 1, EV_SYN, 0, 0)


def build_remote():
    out = b""
    usec = 0
    for code in (105, 106):
        out += rec(1000, usec, EV_MSC, MSC_SCAN, code)
        out += key(usec + 1, code, 1)
        if code == 106:
            out += key(usec + 3, code, 2)   # autorepeat
            usec += 2
        out += key(usec + 3, code, 0)
        usec += 5
    for code, base in ((28, 20), (172, 30), (116, 40), (158, 50)):
        out += key(base, code, 1)
        out += key(base + 2, code, 0)
    return out


def build_orphan():
    out = b""
    out += key(0, 105, 0)       # release without press
    out += key(2, 106, 2)       # repeat without press
    out += key(4, 767, 1)       # highest valid KEY_ code
    out += key(6, 767, 0)
    out += key(8, 767, 2)       # orphan repeat
    out += key(10, 900, 1)      # beyond KEY_MAX: must not touch the bitmap
    out += key(12, 900, 0)
    return out


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    fixtures = os.path.join(here, "fixtures")
    os.makedirs(fixtures, exist_ok=True)
    for name, data in (
        ("remote-old-kernel.events", build_remote()),
        ("orphan-and-bounds.events", build_orphan()),
    ):
        path = os.path.join(fixtures, name)
        with open(path, "wb") as f:
            f.write(data)
        print("%s %d bytes %d records" % (name, len(data), len(data) // 16))


if __name__ == "__main__":
    main()
