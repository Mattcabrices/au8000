#!/usr/bin/env python3
"""Boot the independent runtime initramfs under QEMU virt (generic emulation).

This is not AU8000 hardware/boot proof. It verifies that au-init starts as PID 1,
launches au-demo, logs capabilities, and powers the guest off cleanly.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
from datetime import datetime, timezone

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SDK = "/var/tmp/au8000-development-sdk"
QEMU = os.path.join(SDK, "usr/bin/qemu-system-arm")
KERNEL = os.path.join(ROOT, "local", "independent-os", "downloads",
                      "vmlinuz-lts-6.12.115")
KERNEL_SHA = "d95826899ef1c3e05286efa15fdb4b4f985fa841f288533e94620d8fd7b1741a"
OUTDIR = os.path.join(ROOT, "local", "os-platform-hardening")
INITRD = os.path.join(OUTDIR, "au8000-os-platform.cpio.gz")
MANIFEST = os.path.join(OUTDIR, "initramfs-manifest.json")
RESULT = os.path.join(OUTDIR, "qemu-result.json")


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    for path in (QEMU, KERNEL, INITRD, MANIFEST):
        if not os.path.exists(path):
            sys.exit("missing required input: %s" % path)
    if sha(KERNEL) != KERNEL_SHA:
        sys.exit("kernel hash differs from recorded Alpine provenance")
    manifest = json.load(open(MANIFEST, encoding="utf-8"))
    if sha(INITRD) != manifest["initramfs"]["sha256"]:
        sys.exit("initramfs hash differs from its manifest")

    guest = os.path.join(SDK, "tmp", "au8000-os-platform-hardening")
    if os.path.isdir(guest):
        shutil.rmtree(guest)
    os.makedirs(guest)
    shutil.copyfile(KERNEL, os.path.join(guest, "kernel"))
    shutil.copyfile(INITRD, os.path.join(guest, "initramfs.gz"))

    cmd = ["chroot", SDK, "/usr/bin/qemu-system-arm",
           "-machine", "virt", "-cpu", "cortex-a15", "-accel", "tcg",
           "-m", "384", "-smp", "2",
           "-kernel", "/tmp/au8000-os-platform-hardening/kernel",
           "-initrd", "/tmp/au8000-os-platform-hardening/initramfs.gz",
           "-append", "console=ttyAMA0 rdinit=/init panic=1",
           "-display", "none", "-serial", "stdio", "-monitor", "none",
           "-nic", "none", "-no-reboot"]

    start = datetime.now(timezone.utc)
    timed_out = False
    exit_code = None
    data = b""
    try:
        result = subprocess.run(cmd, stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=60)
        data = result.stdout
        exit_code = result.returncode
    except subprocess.TimeoutExpired as error:
        timed_out = True
        data = error.stdout or b""
    finally:
        shutil.rmtree(guest, ignore_errors=True)

    text = data.decode("utf-8", errors="replace").replace("\r", "")
    log_path = os.path.join(OUTDIR, "qemu-" + start.strftime("%Y%m%dT%H%M%SZ") + ".log")
    with open(log_path, "w", encoding="utf-8") as f:
        f.write(text)

    checks = {
        "au_init_start": "AU_INIT_START" in text,
        "pid1": "pid1=1" in text,
        "demo_start": "AU_DEMO_START" in text,
        "demo_selftest": "AU_DEMO_SELFTEST_BEGIN" in text,
        "demo_ok": "AU_DEMO_OK" in text,
        "system_json": '"schema":"au-system/1"' in text,
        "capability_report": "CapEff:" in text,
        "poweroff": "AU_INIT_POWEROFF" in text,
        "no_panic": "Kernel panic" not in text,
        "clean_exit": (not timed_out) and exit_code == 0,
    }
    passed = all(checks.values())
    report = {
        "schema": "au8000.os-platform.qemu-demo/1",
        "hardware_target": "QEMU virt ARMv7 ONLY",
        "tv_boot_tested": False,
        "kernel": {"path": os.path.relpath(KERNEL, ROOT), "sha256": KERNEL_SHA},
        "initramfs": {"path": os.path.relpath(INITRD, ROOT),
                      "sha256": manifest["initramfs"]["sha256"]},
        "command": cmd,
        "start_utc": start.isoformat(),
        "seconds": (datetime.now(timezone.utc) - start).total_seconds(),
        "exit_code": exit_code,
        "timed_out": timed_out,
        "checks": checks,
        "passed": passed,
        "log": os.path.relpath(log_path, ROOT),
    }
    with open(RESULT, "w", encoding="utf-8") as f:
        json.dump(report, f, indent=2)
        f.write("\n")

    for line in text.splitlines():
        if line.startswith(("AU_INIT_", "AU_DEMO_", "Linux version", "Kernel panic")):
            print(line)
    print(json.dumps({"passed": passed, "exit_code": exit_code,
                      "timed_out": timed_out, "log": report["log"]}, indent=2))
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
