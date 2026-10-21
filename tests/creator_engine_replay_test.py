import hashlib
import io
import subprocess
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from creator_engine_replay import copy_historical_exporter


class ExporterHistoryTest(unittest.TestCase):
    def test_hash_selects_complete_archived_package_without_patching_source(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            current = root / "current"
            current.mkdir()
            (current / "static-snapshot.js").write_bytes(b"new snapshot")
            expected = hashlib.sha256(b"old snapshot").hexdigest()
            buffer = io.BytesIO()
            with tarfile.open(fileobj=buffer, mode="w") as archive:
                for name, data in (("static-snapshot.js", b"old snapshot"), ("scene-script.js", b"old rendering rules")):
                    info = tarfile.TarInfo(name)
                    info.size = len(data)
                    archive.addfile(info, io.BytesIO(data))
            def git(command, **kwargs):
                if "log" in command:
                    return b"new\nold\n"
                if "show" in command:
                    return b"old snapshot" if command[-1].startswith("old:") else b"new snapshot"
                self.assertIn("archive", command)
                return buffer.getvalue()
            with patch.object(subprocess, "check_output", side_effect=git):
                result = copy_historical_exporter(current, root / "copy", expected, root)
            self.assertEqual(result["commit"], "old")
            self.assertEqual((root / "copy/scene-script.js").read_bytes(), b"old rendering rules")
            self.assertEqual((current / "static-snapshot.js").read_bytes(), b"new snapshot")

    def test_unknown_hash_fails_instead_of_using_current_exporter(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            with patch.object(subprocess, "check_output", return_value=b""):
                with self.assertRaisesRegex(ValueError, "No historical exporter"):
                    copy_historical_exporter(root, root / "copy", "unknown", root)
            self.assertFalse((root / "copy").exists())


if __name__ == "__main__":
    unittest.main()
