"""Release provenance must cover same-named headers and reject missing inputs."""
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from userspace_sources import source_hashes


class SourceHashes(unittest.TestCase):
    def test_colliding_names_cycles_and_content_changes(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "a").mkdir()
            (root / "b").mkdir()
            (root / "main.c").write_text('#include "a/config.h"\n#include "b/config.h"\n')
            (root / "a/config.h").write_text('#include "../main.c"\n#define A 1\n')
            (root / "b/config.h").write_text('#define B 2\n')
            before = source_hashes(root / "main.c", root)
            self.assertEqual(set(before), {"main.c", "a/config.h", "b/config.h"})
            (root / "b/config.h").write_text('#define B 3\n')
            after = source_hashes(root / "main.c", root)
            self.assertNotEqual(before["b/config.h"], after["b/config.h"])
            self.assertEqual(before["a/config.h"], after["a/config.h"])

    def test_missing_dependency_fails_closed(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "main.c").write_text('#include "missing.h"\n')
            with self.assertRaises(FileNotFoundError):
                source_hashes(root / "main.c", root)

    def test_existing_outside_dependency_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            outer = Path(temp)
            root = outer / "project"
            root.mkdir()
            (outer / "external.h").write_text("/* outside */\n")
            (root / "main.c").write_text('#include "../external.h"\n')
            with self.assertRaisesRegex(ValueError, "escapes project"):
                source_hashes(root / "main.c", root)


if __name__ == "__main__":
    unittest.main()
