"""Existing release retries must rerun smoke tests before selection."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class InstallRetry(unittest.TestCase):
    def test_existing_release_failure_then_recovery(self):
        with tempfile.TemporaryDirectory(prefix="au8000-install-test-") as tmp:
            root = Path(tmp)
            base = root / "project"
            release = "0.8-0123456789ab"
            target = base / "releases" / release
            target.mkdir(parents=True)
            (target / "payload").write_bytes(b"verified fixture\n")
            (target / "manifest.json").write_text("{}\n")
            checksum = hashlib.sha256((target / "payload").read_bytes()).hexdigest()
            (target / "SHA256SUMS").write_text(checksum + "  payload\n")
            calls = root / "calls"
            fail = root / "fail"
            fail.touch()
            fake = root / "fake-dotnet"
            fake.write_text("#!/bin/sh\necho invoked >> '" + str(calls) + "'\n"
                            "if [ -f '" + str(fail) + "' ]; then exit 9; fi\nexit 0\n")
            fake.chmod(0o700)
            text = (ROOT / "tools/install-userspace.sh").read_text()
            text = text.replace("BASE=/opt/usr/local/au8000", "BASE=" + str(base))
            text = text.replace("RELEASE=__RELEASE__", "RELEASE=" + release, 1)
            text = text.replace("/usr/bin/dotnet", str(fake))
            installer = root / "install.sh"
            installer.write_text(text)
            failed = subprocess.run(["/bin/sh", str(installer)], capture_output=True, timeout=5)
            self.assertEqual(failed.returncode, 9, failed.stdout + failed.stderr)
            self.assertNotIn(b"INSTALLED_RELEASE=", failed.stdout)
            self.assertEqual(len(calls.read_text().splitlines()), 1)
            fail.unlink()
            passed = subprocess.run(["/bin/sh", str(installer)], capture_output=True, timeout=5)
            self.assertEqual(passed.returncode, 0, passed.stdout + passed.stderr)
            self.assertIn(b"INSTALLED_RELEASE=", passed.stdout)
            self.assertEqual(len(calls.read_text().splitlines()), 5)
            (target / "payload").write_bytes(b"changed\n")
            rejected = subprocess.run(["/bin/sh", str(installer)], capture_output=True, timeout=5)
            self.assertNotEqual(rejected.returncode, 0)
            self.assertEqual(len(calls.read_text().splitlines()), 5)


if __name__ == "__main__":
    if os.name == "nt":
        raise SystemExit(subprocess.call(["wsl", "-d", "archlinux", "--exec", "python3",
            "/mnt/c/AU8000/tools/tests/test-install-userspace.py"]))
    unittest.main()
