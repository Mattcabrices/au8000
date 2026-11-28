"""Native app command construction and identity rejection before device use."""
import importlib.util
import os
from pathlib import Path
import shlex
import subprocess
import sys
import unittest
ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("native_app", ROOT / "tools/native-app.py")
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

def record():
    value = {"id": "au-system", "version": "0.1.0", "package_sha256": "a"*64,
             "entry_sha256": "b"*64}
    value["directory"] = module.BASE + "/packages/au-system-0.1.0-" + "a"*12
    value["entry"] = value["directory"] + "/bin/au-system"
    return value

class NativeCommands(unittest.TestCase):
    def test_argv_is_data_and_both_hashes_checked(self):
        argv = ["--json", "a 'quote' $HOME ; value", "line\nbreak"]
        script = module.run_script(record(), "0.8-0123456789ab", argv)
        subprocess.run(["/bin/sh", "-n"], input=script.encode(), check=True)
        parsed = shlex.split(script.split("exec ",1)[1])
        self.assertEqual(parsed[-len(argv):], argv)
        self.assertEqual(script.count("sha256sum -c -"), 2)

    def test_invalid_identity_and_path_rejected(self):
        for key,value in (("id","a; echo bad"),("version","1; bad"),
                          ("package_sha256","not-a-hash"),("entry_sha256","x"),
                          ("directory","/tmp"),("entry","/bin/sh")):
            app = record()
            app[key] = value
            with self.assertRaises(ValueError):
                module.run_script(app, "0.8-0123456789ab", [])
        with self.assertRaises(ValueError):
            module.run_script(record(), "../other-runtime", [])

    def test_catalog_has_newlines_and_default_argv(self):
        app = record()
        app["default_args"] = ["summary"]
        script = module.install_script(app, "au-system-0.1.0", "c"*64)
        lines = script.splitlines()
        first = next(i for i,line in enumerate(lines) if line.startswith("cat > "))
        last = lines.index("AU8000_APP_METADATA", first + 1)
        command = "cat <<'AU8000_APP_METADATA'\n" + "\n".join(lines[first+1:last+1]) + "\n"
        emitted = subprocess.check_output(["/bin/sh", "-c", command])
        self.assertTrue(emitted.startswith(b"AUAPP1\nid=au-system\n"), emitted)
        self.assertTrue(emitted.endswith(b"arguments=summary\n"), emitted)
        self.assertNotIn(b"\\n", emitted)
        app["default_args"] = ["summary;echo"]
        with self.assertRaises(ValueError):
            module.install_script(app, "au-system-0.1.0", "c"*64)

    def test_installer_syntax_and_immutable_destination(self):
        script = module.install_script(record(), "au-system-0.1.0", "c"*64)
        subprocess.run(["/bin/sh", "-n"], input=script.encode(), check=True)
        self.assertIn(record()["directory"],script)
        self.assertIn("sha256sum -c SHA256SUMS",script)
        self.assertIn("manifest.json",script)
        self.assertIn('if [ -e "$FINAL" ]',script)
        self.assertNotIn("/etc/",script)

if __name__ == "__main__":
    if os.name == "nt":
        raise SystemExit(subprocess.call(["wsl","-d","archlinux","--exec","python3",
            "/mnt/c/AU8000/tools/tests/test-native-app.py"]))
    unittest.main()
