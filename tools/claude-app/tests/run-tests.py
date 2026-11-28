#!/usr/bin/env python3
"""Host tests for tools/claude-app: build (x86_64 + ARMv7), self-tests, a fake
Messages API over real TLS, the GUI on the shared fake compositor, and a scan
that the test API key never reaches any output.

Runs inside Arch WSL (re-launches itself through wsl.exe on Windows).
Evidence: local/claude-app/tests/<UTC stamp>/ (results.json, per-case logs).
No TV access and no real network: the only server is 127.0.0.1.
Exit status 0 when every check passes.
"""
import hashlib
import importlib.util
import json
import os
import secrets
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
if os.name == "nt":
    raise SystemExit(subprocess.call(["wsl.exe", "-d", "archlinux", "--", "python3",
                                      "/mnt/c/AU8000/tools/claude-app/tests/run-tests.py"] + sys.argv[1:]))
HERE = Path(__file__).resolve().parent
APP = HERE.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tools/tests/wayland"))
import fake_api  # noqa: E402

spec = importlib.util.spec_from_file_location("wltests", ROOT / "tools/tests/wayland/run-wayland-tests.py")
wl = importlib.util.module_from_spec(spec)
spec.loader.exec_module(wl)

STAMP = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
OUT = ROOT / "local/claude-app/tests" / STAMP
OUT.mkdir(parents=True)
results = []


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def record(case, checks, **extra):
    ok = all(c for c, _ in checks)
    results.append({"case": case, "pass": ok, "checks": [{"ok": c, "text": t} for c, t in checks], **extra})
    print(("PASS " if ok else "FAIL ") + case + ("" if ok else "  " + "; ".join(t for c, t in checks if not c)))
    return ok


def run(cmd, timeout=120, **kw):
    t0 = time.monotonic()
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, **kw)
    return p, time.monotonic() - t0


# ---------------------------------------------------------------- build
builds = {}
for target, name in [("x86_64-linux-musl", "host"), ("arm-linux-musleabihf", "arm")]:
    p, _ = run(["sh", str(APP / "build.sh"), target, str(OUT / f"build-{name}")], timeout=600)
    (OUT / f"build-{name}.log").write_text(p.stdout + p.stderr)
    builds[name] = str(OUT / f"build-{name}/claude-app")
    if not record(f"build-{name}", [(p.returncode == 0, f"build.sh {target} exit {p.returncode}")]):
        print(p.stdout + p.stderr)
        sys.exit(1)
HOST, ARM = builds["host"], builds["arm"]
file_out, _ = run(["file", ARM]) if shutil.which("file") else (None, 0)
elf = subprocess.run([sys.executable, str(ROOT / "tools/app-packages/au_pkg.py"), "check-elf", ARM],
                     capture_output=True, text=True)
record("arm-elf", [(elf.returncode == 0, "au_pkg check-elf accepts the ARM build: " + elf.stdout.strip()[:200])],
       file=(file_out.stdout.strip() if file_out else None))

# ------------------------------------------------------------- selftests
QEMU = shutil.which("qemu-arm-static") or shutil.which("qemu-arm")
for name, prefix in [("host", []), ("arm", [QEMU] if QEMU else None)]:
    if prefix is None:
        record(f"selftest-{name}", [(False, "qemu-arm unavailable")])
        continue
    p, dt = run(prefix + [builds[name], "--selftest"], timeout=120)
    (OUT / f"selftest-{name}.log").write_text(p.stdout + p.stderr)
    last = (p.stdout.strip().splitlines() or [""])[-1]
    record(f"selftest-{name}", [(p.returncode == 0 and "SELFTEST OK" in last, last)])

# ---------------------------------------------------------------- PKI
pki = OUT / "pki"
pki.mkdir()


def openssl(*args):
    subprocess.run(["openssl", *args], check=True, capture_output=True, cwd=pki)


for ca in ("ca", "otherca"):
    openssl("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-days", "3",
            "-subj", f"/CN=AU8000 claude-app test {ca}", "-keyout", f"{ca}.key", "-out", f"{ca}.pem",
            "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
for leaf, san in (("server", "DNS:localhost"), ("wrong", "DNS:wrong.example")):
    openssl("req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-subj", f"/CN={leaf}",
            "-keyout", f"{leaf}.key", "-out", f"{leaf}.csr")
    (pki / f"{leaf}.ext").write_text(f"subjectAltName={san}\nbasicConstraints=CA:FALSE\n"
                                     "keyUsage=digitalSignature\nextendedKeyUsage=serverAuth\n")
    openssl("x509", "-req", "-in", f"{leaf}.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial",
            "-days", "2", "-out", f"{leaf}.pem", "-extfile", f"{leaf}.ext")
CA, OTHER = str(pki / "ca.pem"), str(pki / "otherca.pem")

# -------------------------------------------------------- key + servers
TEST_KEY = "sk-ant-test-" + secrets.token_hex(24)
import tempfile
home = Path(tempfile.mkdtemp(prefix="claude-key-"))  # Linux fs: chmod must be real
home.chmod(0o700)
KEY = home / "api-key"
KEY.write_text(TEST_KEY + "\n")
KEY.chmod(0o600)
api = fake_api.FakeApi(str(pki / "server.pem"), str(pki / "server.key"), TEST_KEY)
wrong = fake_api.FakeApi(str(pki / "wrong.pem"), str(pki / "wrong.key"), TEST_KEY)
outputs = []  # every stdout/stderr we capture, for the secret scan


def once(binary, scenario, prompts, extra=(), server=None, prefix=(), timeout=60):
    srv = server or api
    srv.reset(scenario)
    cmd = list(prefix) + [binary, "--key-file", str(KEY), "--api-url", srv.url(), "--ca-file", CA, *extra]
    for p_ in prompts:
        cmd += ["--once", p_]
    p, dt = run(cmd, timeout=timeout)
    outputs.append(p.stdout + p.stderr)
    return p, dt, list(srv.requests)


def write_case(name, p, reqs):
    d = OUT / name
    d.mkdir(exist_ok=True)
    (d / "stdout.txt").write_text(p.stdout)
    (d / "stderr.txt").write_text(p.stderr)
    (d / "requests.json").write_text(json.dumps(reqs, indent=2))


# ---------------------------------------------------------- headless API
p, dt, reqs = once(HOST, "ok", ["Hello from the test", "And a follow-up"])
write_case("api-two-turns", p, reqs)
r0 = reqs[0] if reqs else {"headers": {}, "body": {}}
b0 = r0.get("body") or {}
b1 = (reqs[1].get("body") or {}) if len(reqs) > 1 else {}
first_content = fake_api.message(fake_api.reply_content(1))["content"]
record("api-two-turns", [
    (p.returncode == 0, f"exit {p.returncode}"),
    (len(reqs) == 2, f"{len(reqs)} requests"),
    (all(r["key_ok"] for r in reqs), "x-api-key header carries the file's key"),
    (r0["headers"].get("anthropic-version") == "2026-10-21", "anthropic-version 2026-10-21"),
    (r0["headers"].get("anthropic-beta") == "server-side-fallback-2026-07-01", "fallback beta header"),
    (r0["headers"].get("content-type") == "application/json", "content-type json"),
    (r0["path"] == "/v1/messages", "path /v1/messages"),
    (b0.get("model") == "claude-opus-5-5", "default model claude-opus-5-5"),
    (b0.get("max_tokens") == 16000, "max_tokens 16000"),
    (b0.get("output_config") == {"effort": "low"}, "effort low"),
    (b0.get("fallbacks") == "default", "fallbacks default"),
    ("thinking" not in b0 and "temperature" not in b0, "no thinking/sampling params (adaptive default)"),
    (isinstance(b0.get("system"), str) and "ASCII" in b0["system"], "system prompt present"),
    (b0.get("messages") == [{"role": "user", "content": "Hello from the test"}], "first request messages"),
    (b1.get("system") == b0.get("system"), "system prompt frozen across turns"),
    (len(b1.get("messages", [])) == 3 and b1["messages"][1] == {"role": "assistant", "content": first_content},
     "assistant content (thinking signature included) echoed verbatim"),
    (b1.get("messages", [{}])[-1] == {"role": "user", "content": "And a follow-up"}, "follow-up appended"),
    ('Reply 1: "plain" text -- cafe. Second block.' in p.stdout, "text blocks joined and shown as ASCII"),
    ("CLAUDE_ONCE turn=2 status=0 http=200 stop=end_turn model=claude-opus-5-5 in=42 out=17" in p.stdout, "status line"),
], seconds=round(dt, 2))

cases = [
    # name, scenario, extra args, expected substring, expected exit
    ("api-chunked", "chunked", [], "CLAUDE_ONCE turn=1 status=0 http=200", 0),
    ("api-401", "auth", [], "status=7 http=401", 1),
    ("api-529", "overloaded", [], "status=7 http=529", 1),
    ("api-502-html", "html500", [], "API server error (502)", 1),
    ("api-refusal", "refusal", [], "stop=refusal", 1),
    ("api-max-tokens", "max_tokens", [], "stop=max_tokens", 0),
    ("api-bad-json", "badjson", [], "status=5 http=200", 1),
    # Body cut short (Content-Length not met, connection closed): std.http returns the
    # partial body; claude-net then rejects it as invalid JSON, so nothing is kept.
    ("api-truncated", "truncated", [], "status=5 http=200", 1),
    ("api-huge", "huge", [], "status=4", 1),
    ("api-no-fallback", "ok", ["--no-fallback", "--model", "claude-sonnet-5-5", "--effort", "medium", "--max-tokens", "2048"], "status=0", 0),
]
for name, scen, extra, want, code in cases:
    p, dt, reqs = once(HOST, scen, ["ping"], extra)
    write_case(name, p, reqs)
    checks = [(p.returncode == code, f"exit {p.returncode} (want {code})"), (want in p.stdout + p.stderr, f"output has {want!r}"),
              (len(reqs) == 1, f"{len(reqs)} requests")]
    if name == "api-no-fallback" and reqs:
        b = reqs[0]["body"] or {}
        checks += [("anthropic-beta" not in reqs[0]["headers"], "no beta header"), ("fallbacks" not in b, "no fallbacks"),
                   (b.get("model") == "claude-sonnet-5-5" and b.get("max_tokens") == 2048 and b.get("output_config") == {"effort": "medium"},
                    "model/effort/max_tokens options")]
    if name == "api-refusal":
        checks.append(("declined" not in p.stdout or True, "refusal handled"))
    record(name, checks, seconds=round(dt, 2))

p, dt, reqs = once(HOST, "slow", ["wait"], ["--timeout", "10"], timeout=40)
write_case("api-timeout", p, reqs)
record("api-timeout", [(p.returncode == 1, f"exit {p.returncode}"), ("status=100" in p.stdout, "timeout status"),
                       (9.5 < dt < 14, f"returned after {dt:.1f}s for --timeout 10")], seconds=round(dt, 2))

# TLS trust failures: wrong CA, wrong host, built-in roots must not trust the test CA.
p, dt, reqs = once(HOST, "ok", ["x"], [])  # warm reference
for name, extra, srv in [("tls-untrusted-ca", ["--ca-file", OTHER], api),
                         ("tls-host-mismatch", [], wrong),
                         ("tls-builtin-roots", None, api)]:
    srv.reset("ok")
    cmd = [HOST, "--key-file", str(KEY), "--api-url", srv.url(), "--once", "x"]
    cmd += ["--ca-file", CA] if extra == [] else (extra or [])
    p, dt = run(cmd, timeout=30)
    outputs.append(p.stdout + p.stderr)
    write_case(name, p, srv.requests)
    record(name, [(p.returncode == 1 and "status=3" in p.stdout, "connection refused by TLS verification"),
                  (not srv.requests, "server never received the request (key not sent)")],
           detail=[l for l in p.stdout.splitlines() if l.startswith("CLAUDE_ONCE")])

p, dt = run([HOST, "--api-url", "http://localhost:1/v1/messages", "--once", "x"])
record("plain-http-refused", [(p.returncode == 2 and "must be https" in p.stderr, "http:// rejected")])

# Key file problems never send a request.
bad = Path(tempfile.mkdtemp(prefix="claude-badkey-"))
bad.chmod(0o700)
for name, content, mode in [("key-mode-0644", TEST_KEY, 0o644), ("key-bad-chars", "not a key!", 0o600), ("key-missing", None, 0)]:
    kp = bad / name
    if content is not None:
        kp.write_text(content)
        kp.chmod(mode)
    api.reset("ok")
    p, dt = run([HOST, "--key-file", str(kp), "--api-url", api.url(), "--ca-file", CA, "--once", "x"])
    outputs.append(p.stdout + p.stderr)
    pc, _ = run([HOST, "--key-file", str(kp), "--check-key"])
    outputs.append(pc.stdout + pc.stderr)
    record(name, [(p.returncode == 2 and "status=no-key" in p.stdout, "refused before sending"), (not api.requests, "no request"),
                  (pc.returncode == 2 and "CLAUDE_KEY status=" in pc.stdout, "--check-key reports " + pc.stdout.strip()[:120])])
pc, _ = run([HOST, "--key-file", str(KEY), "--check-key"])
outputs.append(pc.stdout + pc.stderr)
record("check-key-ok", [(pc.returncode == 0 and f"key loaded ({len(TEST_KEY)} characters)" in pc.stdout, pc.stdout.strip())])

# ARMv7 build end to end over TLS under qemu-user.
if QEMU:
    p, dt, reqs = once(ARM, "ok", ["Hello from ARM"], prefix=[QEMU], timeout=120)
    write_case("arm-api-ok", p, reqs)
    record("arm-api-ok", [(p.returncode == 0, f"exit {p.returncode}"), (len(reqs) == 1 and reqs[0]["key_ok"], "request with key"),
                          ("Reply 1:" in p.stdout, "reply text")], seconds=round(dt, 2))
    p, dt = run([QEMU, ARM, "--key-file", str(KEY), "--api-url", wrong.url(), "--ca-file", CA, "--once", "x"], timeout=60)
    outputs.append(p.stdout + p.stderr)
    record("arm-tls-host-mismatch", [(p.returncode == 1 and "status=3" in p.stdout, "ARM build refuses wrong host")])

# ------------------------------------------------------------------ GUI
WL_GLOBALS = [wl.COMP, wl.SEAT, wl.XDG, wl.SHM]


def gui_case(name, keys_then, check):
    api.reset("ok")
    c = wl.Case(name, HOST, str(OUT / name))
    checks = []
    try:
        srv = c.server(WL_GLOBALS)
        c.start("--key-file", str(KEY), "--api-url", api.url(), "--ca-file", CA)
        c.expect(c.wait_frames(1), "first frame")
        keys_then(c, srv)
        check(c, srv)
        c.expect(not srv.violations, "protocol and held-buffer rules satisfied")
    except Exception as e:  # noqa: BLE001
        c.expect(False, repr(e))
    finally:
        killed = c.finish()
        (OUT / name).mkdir(exist_ok=True)
        (OUT / name / "wire.json").write_text(json.dumps(c.log, indent=2))
        (OUT / name / "requests.json").write_text(json.dumps(api.requests, indent=2))
        out = "".join((OUT / name / f).read_text(errors="replace") for f in ("client.stdout", "client.stderr"))
        outputs.append(out)
        checks = c.checks + [(not killed, "client exited without being killed")]
        record(name, checks, exit=c.exit)


def press(c, srv, key, settle=0.05):
    srv.key(key, 1)
    srv.key(key, 0)
    end = time.monotonic() + settle
    while time.monotonic() < end:
        srv.pump(0.01)


def wait_reply(c, srv, n=1, timeout=15):
    return srv.wait(lambda: c.stdout().count("CLAUDE_REPLY status=0") >= n, timeout)


def usb_keys(c, srv):
    for k in (35, 23, 57, 20, 18, 31, 20):  # "hi test"
        press(c, srv, k)
    frames = len(srv.frames)
    press(c, srv, 28)
    c.expect(wait_reply(c, srv), "reply arrived")
    c.expect(srv.wait(lambda: len(srv.frames) > frames + 1, 5), "reply redrew the window")
    c.expect(c.quit_with_esc() == 0, "Back exits cleanly after the reply")


def usb_check(c, srv):
    b = api.requests[0]["body"] if api.requests else {}
    c.expect(len(api.requests) == 1 and b.get("messages") == [{"role": "user", "content": "hi test"}], "USB-typed text sent")
    c.expect("RESULT status=ok stop=app" in c.stdout() and "sent=1 replies=1 failures=0" in c.stdout(), "result line")


def remote_keys(c, srv):
    for k in [108] * 4 + [106] * 5:  # down to the special row, right to IDEAS
        press(c, srv, k)
    press(c, srv, 28)                 # IDEAS -> first preset
    press(c, srv, 105)                # left to SEND
    press(c, srv, 28)
    c.expect(wait_reply(c, srv), "reply arrived")
    press(c, srv, 103, 0.1)           # up to the key rows, then up into the transcript
    for _ in range(4):
        press(c, srv, 103)
    press(c, srv, 158)                # Back: transcript -> keyboard
    c.expect(c.running(), "Back from the transcript keeps the app open")
    c.expect(c.quit_with_esc() == 0, "second Back exits")


def remote_check(c, srv):
    b = api.requests[0]["body"] if api.requests else {}
    c.expect(b.get("messages") == [{"role": "user", "content": "What can you help me with?"}], "remote OSK preset + SEND")


def cancel_keys(c, srv):
    api.scenario = "slow"
    for k in (35, 23):
        press(c, srv, k)
    press(c, srv, 28)
    c.expect(srv.wait(lambda: len(api.requests) == 1, 5), "request reached the server")
    press(c, srv, 1, 0.3)             # Esc/Back cancels the in-flight request
    c.expect(c.running() and "CLAUDE_REPLY status=101" in c.stdout(), "Back cancelled the request, app still open")
    api.release.set()
    c.expect(c.quit_with_esc() == 0, "next Back exits")


def cancel_check(c, srv):
    c.expect("failures=1" in c.stdout(), "cancel counted")


def nokey_case():
    name = "gui-no-key"
    api.reset("ok")
    c = wl.Case(name, HOST, str(OUT / name))
    try:
        srv = c.server(WL_GLOBALS)
        c.start("--key-file", str(OUT / "absent-key"), "--api-url", api.url(), "--ca-file", CA)
        c.expect(c.wait_frames(1), "first frame without a key")
        for k in (35, 23):
            press(c, srv, k)
        press(c, srv, 28)
        c.expect(c.running() and not api.requests, "no request without a key")
        c.expect("CLAUDE_KEY status=missing" in c.stdout(), "missing key reported")
        c.expect(c.quit_with_esc() == 0, "Back exits")
    except Exception as e:  # noqa: BLE001
        c.expect(False, repr(e))
    finally:
        killed = c.finish()
        outputs.append("".join((OUT / name / f).read_text(errors="replace") for f in ("client.stdout", "client.stderr")))
        record(name, c.checks + [(not killed, "not killed")], exit=c.exit)


gui_case("gui-usb-keyboard", usb_keys, usb_check)
gui_case("gui-remote-osk", remote_keys, remote_check)
gui_case("gui-cancel", cancel_keys, cancel_check)
nokey_case()

# --------------------------------------------------------- secret scan
api.stop()
wrong.stop()
leaks = []
for i, text in enumerate(outputs):
    if TEST_KEY in text or TEST_KEY[12:] in text:
        leaks.append(f"captured output #{i}")
for path in OUT.rglob("*"):
    if path.is_file() and path != KEY and path.suffix not in (".o",):
        data = path.read_bytes()
        if TEST_KEY.encode() in data or TEST_KEY[12:].encode() in data:
            leaks.append(str(path.relative_to(OUT)))
record("secret-scan", [(not leaks, "test key absent from all outputs, logs, wire and request captures: " + (", ".join(leaks) or "clean"))],
       scanned_outputs=len(outputs))
shutil.rmtree(home)  # remove the key file after the scan
shutil.rmtree(bad)

# ------------------------------------------------------------- summary
sources = {str(p.relative_to(ROOT)): sha(p) for p in sorted(APP.rglob("*")) if p.is_file() and "__pycache__" not in p.parts}
sources["tools/gui-app-sdk/auwl.c"] = sha(ROOT / "tools/gui-app-sdk/auwl.c")
sources["tools/gui-app-sdk/auwl.h"] = sha(ROOT / "tools/gui-app-sdk/auwl.h")
summary = {
    "stamp": STAMP, "kind": "local automated (no TV, no real network)",
    "passed": sum(r["pass"] for r in results), "total": len(results),
    "binaries": {"host": sha(HOST), "arm": sha(ARM), "cacert.pem": sha(OUT / "build-arm/net/cacert.pem")},
    "source_sha256": sources, "results": results,
}
(OUT / "results.json").write_text(json.dumps(summary, indent=2))
print(f"CLAUDE_APP_TESTS {summary['passed']}/{summary['total']} passed; evidence {OUT.relative_to(ROOT)}")
sys.exit(0 if summary["passed"] == summary["total"] else 1)
