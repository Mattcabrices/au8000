#!/usr/bin/env python3
"""Regenerate saved proc-style fixtures under tools/core-utils/fixtures/ (deterministic)."""
import os, shutil, sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "fixtures")


def w(root, rel, data):
    p = os.path.join(root, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(data if isinstance(data, bytes) else data.encode("utf-8"))


def proc(root, pid, name: bytes, state=b"S", rss=b"1234 kB", status=True, stat=True):
    if stat:
        w(root, f"proc/{pid}/stat", b"%d (" % pid + name + b") " + state + b" 1 1 1 0 -1 4194560 0 0 0 0 0 0 0 0 20 0 1 0 100 1000 250\n")
    if status:
        w(root, f"proc/{pid}/status", b"Name:\tx\nState:\t" + state + b"\nUid:\t1000\t1000\t1000\t1000\nVmRSS:\t" + rss + b"\nThreads:\t3\n")


DEV_HDR = "Inter-|   Receive                                                |  Transmit\n face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n"
ROUTE_HDR = "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"


def good(root):
    w(root, "uname", "Linux 6.1.0-test armv7l\n")
    w(root, "proc/uptime", "12345.67 40000.12\n")
    w(root, "proc/loadavg", "0.52 0.30 0.10 2/187 4321\n")
    w(root, "proc/meminfo", "MemTotal:        1024000 kB\nMemFree:          200000 kB\nMemAvailable:     600000 kB\nBuffers:           10000 kB\nCached:           300000 kB\nSwapTotal:             0 kB\nSwapFree:              0 kB\n")
    proc(root, 1, b"init")
    proc(root, 42, b"sh")
    proc(root, 100, b"tvui", state=b"R", rss=b"20480 kB")
    w(root, "proc/net/dev", DEV_HDR + "    lo: 1000 10 0 0 0 0 0 0 1000 10 0 0 0 0 0 0\n  eth0: 5000 50 1 2 0 0 0 0 7000 70 3 4 0 0 0 0\n")
    w(root, "proc/net/route", ROUTE_HDR + "eth0\t00000000\t0101A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\neth0\t0001A8C0\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0\n")
    w(root, "proc/mounts", "/dev/root / ext4 rw,relatime 0 0\nproc /proc proc rw 0 0\n/dev/sda1 /mnt/my\\040disk vfat ro,noatime 0 0\n")
    w(root, "statvfs", "/ 8000000000 3000000000 2500000000 500000 400000\n/mnt/my\\040disk 1000 1000 1000 10 10\n")


def malformed(root):
    w(root, "uname", "Linux\n")  # missing fields
    w(root, "proc/uptime", "abc def\n")
    w(root, "proc/loadavg", "0.5 x\n")
    w(root, "proc/meminfo", "MemTotal: lots kB\nMemFree 100 kB\nCached:  99999999999999999999999 kB\n" + "Junk:" + "9" * 3000 + "\n")
    proc(root, 7, b"no-close-paren", stat=False)
    w(root, "proc/7/stat", b"7 (broken S 1 1\n")
    w(root, "proc/net/dev", DEV_HDR + "  eth0: 1 2 3\nnocolon 1 2 3\n  wlan0: " + "1 " * 600 + "\n  ok0: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n")
    w(root, "proc/net/route", ROUTE_HDR + "eth0\tZZZZZZZZ\t00000000\t0001\t0\t0\t0\t00000000\t0\t0\t0\neth0\t0000\n")
    w(root, "proc/mounts", "onlyonefield\n/dev/x /data ext4 rw 0 0\n" + "/dev/" + "y" * 2000 + " /z ext4 rw 0 0\n")
    w(root, "statvfs", "/data notanumber 1 1 1 1\n")


def truncated(root):
    w(root, "uname", "Linux 6.1")
    w(root, "proc/uptime", "123")
    w(root, "proc/loadavg", "0.1 0.2")
    w(root, "proc/meminfo", "MemTotal:   1000 kB\nMemFr")
    w(root, "proc/9/stat", b"9 (trunc")
    w(root, "proc/net/dev", DEV_HDR + "  eth0: 1 2 3 4 5")
    w(root, "proc/net/route", ROUTE_HDR + "eth0\t000000")
    w(root, "proc/mounts", "/dev/root / ex")


def huge(root):
    w(root, "uname", "Linux 6.1.0 armv7l\n")
    w(root, "proc/uptime", "18446744073709551 1\n")  # *1000 fits u64 barely? no -> overflow -> null
    w(root, "proc/loadavg", "999.99 999.99 999.99 4294967295/4294967295 1\n")
    w(root, "proc/meminfo", "MemTotal: 18014398509481983 kB\nMemFree: 18014398509481984 kB\nMemAvailable: 1 kB\n")
    proc(root, 2147483647, b"maxpid", rss=b"18014398509481983 kB")
    w(root, "proc/net/dev", DEV_HDR + "  eth0: 18446744073709551615 18446744073709551615 0 0 0 0 0 0 18446744073709551615 1 0 0 0 0 0 0\n  eth1: 18446744073709551616 1 0 0 0 0 0 0 1 1 0 0 0 0 0 0\n")
    w(root, "proc/net/route", ROUTE_HDR)
    w(root, "proc/mounts", "/dev/big /big xfs rw 0 0\n")
    w(root, "statvfs", "/big 18446744073709551615 18446744073709551615 18446744073709551615 18446744073709551615 0\n")


def oddnames(root):
    w(root, "uname", "Linux 6.1 armv7l\n")
    proc(root, 10, b"a) b (c")          # parens inside comm
    proc(root, 11, b"tab\there\nnl")     # control chars
    proc(root, 12, b'quote"back\\')      # JSON specials
    proc(root, 13, b"\xff\xfe utf\xc3\xa9")  # non-ASCII bytes
    proc(root, 14, b"")                  # empty name
    proc(root, 15, b"x" * 200)           # over-long name -> truncated to 63
    w(root, "proc/net/dev", DEV_HDR + "  we\"ird: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16\n")
    w(root, "proc/mounts", "/dev/a /mnt/tab\\011name ext4 rw 0 0\n")


def disappearing(root):
    w(root, "uname", "Linux 6.1 armv7l\n")
    proc(root, 1, b"init")
    os.makedirs(os.path.join(root, "proc/200"), exist_ok=True)  # exited: dir but no files
    w(root, "proc/300/stat", b"")                               # exited mid-read: empty
    proc(root, 400, b"nostatus", status=False)                  # status vanished -> rss null
    proc(root, 500, b"lastone")
    w(root, "proc/self/.keep", "")                               # non-numeric entry ignored
    # no net/, no mounts, no meminfo: whole sources missing


def missing(root):
    os.makedirs(os.path.join(root, "proc"), exist_ok=True)


def many(root):
    w(root, "uname", "Linux 6.1 armv7l\n")
    for pid in range(1, 301):
        proc(root, pid, b"p%d" % pid)


def main():
    if os.path.isdir(OUT):
        shutil.rmtree(OUT)
    for name, fn in [("good", good), ("malformed", malformed), ("truncated", truncated), ("huge", huge),
                     ("oddnames", oddnames), ("disappearing", disappearing), ("missing", missing), ("many", many)]:
        d = os.path.join(OUT, name)
        os.makedirs(d)
        fn(d)
    print("fixtures written to", OUT)


if __name__ == "__main__":
    sys.exit(main())
