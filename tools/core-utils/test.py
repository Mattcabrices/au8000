#!/usr/bin/env python3
"""Fixture + live smoke checks for au-system. Run inside WSL: python3 test.py BINARY [BINARY...]"""
import json, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
FX = os.path.join(HERE, "fixtures")
fails = 0


def run(binary, args, expect_rc=0):
    p = subprocess.run([binary] + args, capture_output=True, timeout=20)
    if p.returncode != expect_rc:
        raise AssertionError(f"rc={p.returncode} stderr={p.stderr[-400:]!r}")
    return p


def J(binary, fixture, cmd="all", extra=()):
    p = run(binary, ["--json", "--root", os.path.join(FX, fixture), *extra, cmd])
    return json.loads(p.stdout.decode("utf-8"))


def check(name, cond):
    global fails
    print(("PASS " if cond else "FAIL ") + name)
    if not cond:
        fails += 1


def suite(b):
    d = J(b, "good")
    s = d["summary"]
    check("good uname", s["uname"] == {"sysname": "Linux", "release": "6.1.0-test", "machine": "armv7l"})
    check("good uptime ms", s["uptime_ms"] == 12345670 and s["idle_ms"] == 40000120)
    check("good load", s["load"] == [0.52, 0.30, 0.10] and s["tasks_total"] == 187)
    check("good mem bytes", s["memory_bytes"]["total"] == 1024000 * 1024 and s["memory_bytes"]["available"] == 600000 * 1024)
    pr = d["processes"]
    check("good procs sorted", [p["pid"] for p in pr["items"]] == [1, 42, 100])
    check("good rss", pr["items"][2]["rss_bytes"] == 20480 * 1024 and pr["items"][2]["state"] == "R")
    n = d["network"]
    check("good ifaces", [i["name"] for i in n["interfaces"]] == ["lo", "eth0"] and n["interfaces"][1]["tx_dropped"] == 4)
    check("good routes", n["routes_ipv4"][0]["gateway"] == "192.168.1.1" and n["routes_ipv4"][1]["mask"] == "255.255.255.0")
    st = d["storage"]["mounts"]
    check("good mounts pseudo skipped + octal", [m["mountpoint"] for m in st] == ["/", "/mnt/my disk"] and st[1]["read_only"])
    check("good capacity", st[0]["total_bytes"] == 8000000000 and st[0]["avail_bytes"] == 2500000000)
    check("good no warnings", d["warnings"] == [])

    d = J(b, "malformed")
    check("malformed uname null", d["summary"]["uname"] is None and d["summary"]["uptime_ms"] is None and d["summary"]["load"] is None)
    check("malformed mem nulls", d["summary"]["memory_bytes"]["total"] is None and d["summary"]["memory_bytes"]["cached"] is None)
    check("malformed proc counted", d["processes"]["malformed"] == 1 and d["processes"]["listed"] == 0)
    check("malformed iface skip", [i["name"] for i in d["network"]["interfaces"]] == ["ok0"] and d["network"]["interfaces_skipped"] == 3)
    check("malformed routes skip", d["network"]["routes_ipv4"] == [] and d["network"]["routes_skipped"] == 2)
    check("malformed mounts", [m["mountpoint"] for m in d["storage"]["mounts"]] == ["/data"] and d["storage"]["skipped"] == 2
          and d["storage"]["mounts"][0]["total_bytes"] is None)
    check("malformed warnings present", len(d["warnings"]) >= 5)

    d = J(b, "truncated")
    check("truncated summary", d["summary"]["uname"] is None and d["summary"]["uptime_ms"] == 123000 and d["summary"]["load"] is None
          and d["summary"]["memory_bytes"]["total"] == 1024000)
    check("truncated proc", d["processes"]["malformed"] == 1)
    check("truncated net/storage", d["network"]["interfaces"] == [] and d["network"]["routes_ipv4"] == [] and d["storage"]["mounts"] == [])

    d = J(b, "huge")
    check("huge uptime", d["summary"]["uptime_ms"] == 18446744073709551000)
    check("huge mem", d["summary"]["memory_bytes"]["total"] == 18446744073709550592 and d["summary"]["memory_bytes"]["free"] is None)
    check("huge tasks", d["summary"]["tasks_total"] == 4294967295)
    check("huge pid/rss", d["processes"]["items"][0]["pid"] == 2147483647 and d["processes"]["items"][0]["rss_bytes"] == 18446744073709550592)
    i = {x["name"]: x for x in d["network"]["interfaces"]}
    check("huge counter u64max", i["eth0"]["rx_bytes"] == 2**64 - 1 and i["eth1"]["rx_bytes"] is None)
    check("huge capacity", d["storage"]["mounts"][0]["total_bytes"] == 2**64 - 1)

    p = run(b, ["--json", "--root", os.path.join(FX, "oddnames"), "all"])
    raw = p.stdout
    check("oddnames ascii-only json", all(c < 0x80 and (c >= 0x20 or c == 10) for c in raw))
    d = json.loads(raw)
    names = {x["pid"]: x["name"] for x in d["processes"]["items"]}
    check("odd parens", names[10] == "a) b (c")
    check("odd control", names[11] == "tab\there\nnl")
    check("odd quote", names[12] == 'quote"back\\')
    check("odd bytes escaped", names[13] == "ÿþ utfÃ©")
    check("odd empty", names[14] == "")
    check("odd long truncated", len(names[15]) == 63)
    check("odd iface quote", d["network"]["interfaces"][0]["name"] == 'we"ird')
    check("odd mount tab", d["storage"]["mounts"][0]["mountpoint"] == "/mnt/tab\tname")
    h = run(b, ["--root", os.path.join(FX, "oddnames"), "processes"]).stdout
    check("odd human printable", all(32 <= c < 127 or c == 10 for c in h))

    d = J(b, "disappearing")
    pr = d["processes"]
    check("disappear listed", [x["pid"] for x in pr["items"]] == [1, 400, 500] and pr["vanished"] == 2 and pr["seen"] == 5)
    check("disappear status missing -> null rss", pr["items"][1]["rss_bytes"] is None)
    check("disappear sources missing", d["network"]["interfaces_available"] is False and d["storage"]["available"] is False
          and d["summary"]["memory_bytes"]["total"] is None)

    d = J(b, "missing")
    check("missing all-null still valid", d["processes"]["listed"] == 0 and d["summary"]["uname"] is None)
    d = J(b, "many", "processes", ("--max", "50"))
    check("max cap", d["processes"]["listed"] == 50 and d["processes"]["omitted"] == 250 and d["processes"]["truncated"]
          and d["processes"]["items"][-1]["pid"] == 50)

    run(b, ["bogus"], 2); run(b, ["--max", "0", "all"], 2); run(b, ["--max", "99999", "all"], 2); run(b, []
        , 2)
    check("bad args rc=2", True)
    check("version", run(b, ["--version"]).stdout.strip() == b"au-system 0.1.0")

    # live smoke: structural only, no volatile value comparisons
    d = json.loads(run(b, ["--json", "all"]).stdout)
    check("live schema", d["schema"] == "au-system/1" and d["source"] == "live")
    check("live uname present", d["summary"]["uname"] is not None and d["summary"]["memory_bytes"]["total"] is not None)
    check("live has procs incl self-ish", d["processes"]["listed"] > 0)
    check("live has ifaces", d["network"]["interfaces_available"])
    check("live storage mounts", d["storage"]["available"] and len(d["storage"]["mounts"]) > 0)
    run(b, ["all"])
    check("live human rc0", True)
    print(f"live summary: procs listed={d['processes']['listed']} seen={d['processes']['seen']} vanished={d['processes']['vanished']} "
          f"denied={d['processes']['denied']} ifaces={len(d['network']['interfaces'])} routes={len(d['network']['routes_ipv4'])} "
          f"mounts={len(d['storage']['mounts'])} warnings={d['warnings']}")


for b in sys.argv[1:]:
    print(f"=== {b}")
    try:
        suite(b)
    except Exception as e:  # noqa
        fails += 1
        print("FAIL exception", repr(e))
print("TOTAL FAILS:", fails)
sys.exit(1 if fails else 0)
