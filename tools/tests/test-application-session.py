"""Verify bounded launch quoting and refusal to signal a recycled PID."""
import importlib.util
import os
from pathlib import Path
import secrets
import shlex
import subprocess
import sys
import unittest
ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("application_session", ROOT / "tools/application-session.py")
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def state():
    value = {"release": "0.8-0123456789ab", "id": secrets.token_hex(8)}
    value["directory"] = "/tmp/au8000-app-" + value["id"]
    value["socket"] = value["directory"] + "/control"
    return value


class SessionCommands(unittest.TestCase):
    def test_explicit_mode_and_quoting(self):
        session = state()
        path = "/tmp/config with 'quotes' $HOME ; value.conf"
        command = module.start_command(session, 23, config=path)
        subprocess.run(["/bin/sh", "-n"], input=command.encode(), check=True)
        line = next(x for x in command.splitlines() if " </dev/null" in x)
        outer = shlex.split(line.split(" </dev/null", 1)[0])
        self.assertEqual(outer[:2], ["/bin/sh", "-c"])
        self.assertTrue(outer[2].startswith("trap '' HUP; exec "))
        inner = shlex.split(outer[2].split("; exec ", 1)[1])
        self.assertIn("--headless", inner)
        self.assertNotIn("--path", inner)
        self.assertEqual(inner[-2:], ["--config", path])
        self.assertEqual(inner[inner.index("--max-seconds") + 1], "23")
        visible = module.start_command(session, 23, visible=True)
        self.assertNotIn("--headless", visible)
        self.assertIn("/run/wayland-0", visible)

    def test_direct_input_is_visible_and_quoted(self):
        for kwargs in ({"direct_input":True},{"input_path":"/dev/input/event5"}):
            with self.assertRaises(ValueError):
                module.start_command(state(),23,**kwargs)
        path="/dev/input/name with 'quotes' ; $HOME"
        command=module.start_command(state(),23,visible=True,direct_input=True,input_path=path)
        subprocess.run(["/bin/sh","-n"],input=command.encode(),check=True)
        line=next(x for x in command.splitlines() if " </dev/null" in x)
        outer=shlex.split(line.split(" </dev/null",1)[0])
        inner=shlex.split(outer[2].split("; exec ",1)[1])
        self.assertEqual(inner[-3:],["--direct-input","--input-path",path])
        self.assertNotIn("--headless",inner)

    def test_invalid_state_rejected(self):
        for key, value in (("release", "x; unsafe"), ("id", "../bad"),
                           ("directory", "/tmp"), ("socket", "/tmp/other")):
            session = state()
            session[key] = value
            with self.assertRaises(ValueError):
                module.start_command(session, 10)

    def test_stop_refuses_unrelated_live_pid(self):
        session = state()
        directory = Path(session["directory"])
        directory.mkdir(mode=0o700)
        try:
            (directory / "pid").write_text(str(os.getpid()))
            proc = subprocess.run(["/bin/sh", "-c", module.stop_command(session)],
                                  capture_output=True, timeout=3)
            self.assertEqual(proc.returncode, 2)
            self.assertIn(b"PID_IDENTITY_CHANGED", proc.stdout)
            self.assertTrue(directory.is_dir())
            os.kill(os.getpid(), 0)
        finally:
            (directory / "pid").unlink()
            directory.rmdir()

    def test_stop_absent_session_succeeds(self):
        proc = subprocess.run(["/bin/sh", "-c", module.stop_command(state())],
                              capture_output=True, timeout=3)
        self.assertEqual(proc.returncode, 0)
        self.assertIn(b"SESSION_ALREADY_GONE", proc.stdout)


if __name__ == "__main__":
    if os.name == "nt":
        raise SystemExit(subprocess.call(["wsl", "-d", "archlinux", "--exec", "python3",
            "/mnt/c/AU8000/tools/tests/test-application-session.py"]))
    unittest.main()
