"""Test the real headless application/PTY/control lifecycle on Linux."""
import argparse
import json
import os
from pathlib import Path
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/app-control"))
from appctl import SocketTransport, parse_kv, parse_output, output_payload

def wait_for(fn, seconds=5):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = fn()
        if value: return value
        time.sleep(.03)
    raise AssertionError("condition did not become true")

def request(t, op, payload=b"", flags=0):
    rc, body = t.request(op, flags, payload)
    assert rc == 0, (rc, body)
    return body

def main():
    if os.name == "nt":
        return subprocess.call(["wsl", "-d", "archlinux", "--exec", "python3",
            "/mnt/c/AU8000/tools/tests/test-headless-control.py", *sys.argv[1:]])
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", type=Path)
    args = parser.parse_args()
    stamp = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    out = ROOT / "local/headless-integration" / stamp
    out.mkdir(parents=True)
    binary = args.binary
    if not binary:
        source = out / "source"
        (source / "tools").mkdir(parents=True)
        sys.path.insert(0,str(ROOT / "tools"))
        from userspace_sources import source_hashes
        for relative in source_hashes(ROOT / "tools/tvui-prototype.c",ROOT):
            target=source / relative
            target.parent.mkdir(parents=True,exist_ok=True)
            shutil.copy2(ROOT / relative,target)
        path = source / "tools/tvui-prototype.c"
        assert '#include "tvui-headless.h"' in path.read_text()
        binary = out / "tvui-headless-host"
        subprocess.run([str(ROOT / "local/toolchains/zig-0.17.1/zig"), "cc",
            "-target", "x86_64-linux-musl", "-static", "-O1",
            "-fsanitize=undefined", "-fsanitize-trap=undefined",
            str(path), "-o", str(binary)], check=True)
    checks = []
    absent = subprocess.run([str(binary), "--headless", "--max-seconds", "1"],
                            capture_output=True, timeout=5)
    assert absent.returncode == 2 and b"requires --control" in absent.stderr
    checks.append("explicit-control-required")
    with tempfile.TemporaryDirectory(prefix="au8000-headless-") as tmp:
        sock = Path(tmp) / "control"
        config = Path(tmp) / "settings.conf"
        config.write_text("schema_version = 1\ntimezone = UTC0\nclock = 24h\n"
                          "initial_app = files\nfiles_start_dir = " + tmp + "\nmax_seconds = 1\n")
        with (out / "session.log").open("wb") as stream:
            proc = subprocess.Popen([str(binary), "--headless", "--control", str(sock),
                "--max-seconds", "0", "--config", str(config), "--path", "/does/not/exist"], stdout=stream, stderr=stream)
            try:
                wait_for(sock.exists)
                t = SocketTransport(str(sock), timeout=3)
                initial = parse_kv(request(t, 1))
                assert initial["frames"] == "0"
                assert initial["panel"] == "files" and initial["files_path"] == tmp
                time.sleep(1.1)
                assert proc.poll() is None  # CLI zero disables expiry and overrides config's 1.
                checks.append("no-expiry-session-and-cli-precedence")
                checks.append("no-compositor-zero-frames")
                marker = "from PC: $HOME " + chr(96) + "literal" + chr(96) + " 'quotes' ; &"
                submitted = parse_kv(request(t, 2, ("printf '%s\\n' " + shlex.quote(marker)).encode()))
                since = int(submitted["output_offset"])
                def seen():
                    data = parse_output(request(t, 3, output_payload(since, 0)))["data"]
                    return marker.encode() in data.replace(b"\r", b"").split(b"\n")
                wait_for(seen)
                checks.append("literal-command-executed-and-output-read")
                request(t, 2, b"sleep 10")
                wait_for(lambda: parse_kv(request(t, 1))["foreground_busy"] == "1")
                busy, _ = t.request(2, 0, b"echo must-not-run")
                assert busy == 5
                request(t, 4)
                wait_for(lambda: parse_kv(request(t, 1))["foreground_busy"] == "0")
                checks.append("busy-interrupt-recovery")
                request(t, 5, b"network")
                assert parse_kv(request(t, 1))["panel"] == "network"
                request(t, 5, b"files")
                assert parse_kv(request(t, 1))["panel"] == "files"
                checks.append("shared-app-navigation")
                proc.send_signal(signal.SIGTERM)
                assert proc.wait(timeout=5) == 0
                assert not sock.exists()
                checks.append("signal-cleanup")
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=5)
        with (out / "expiry.log").open("wb") as stream:
            expired = subprocess.run([str(binary), "--headless", "--control", str(sock),
                "--max-seconds", "1"], stdout=stream, stderr=stream, timeout=5)
        assert expired.returncode == 0 and not sock.exists()
        checks.append("bounded-session-expiry")
    result = {"passed": True, "binary": str(binary), "checks": checks}
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))
    print("RESULT_PATH", out / "result.json")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
