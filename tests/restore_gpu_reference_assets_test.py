import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import restore_gpu_reference_assets as restore


class HistoricalRestoreTest(unittest.TestCase):
    def run_restore(self, folder, include_frame=True, unsafe_output=False):
        root = Path(folder)
        repo, refs, output = root / "source", root / "references", root / "output"
        atlas = repo / "client/mui/UIAtlas2/Test"
        atlas.mkdir(parents=True); refs.mkdir()
        current = {"Sheet.png.meta": {"uuid": "texture"},
                   "Sheet.plist.meta": {"uuid": "atlas", "subMetas": {}}}
        for name, data in current.items():
            (atlas / name).write_text(json.dumps(data), encoding="utf-8")
        (atlas / "Sheet.png").write_bytes(b"current pixels")
        (atlas / "Sheet.plist").write_bytes(b"current frame layout")
        state = {"schema": "prefab-static-node-state", "generatedAt": "2026-09-27T03:33:58Z",
                 "prefabUuid": "prefab", "sourcePrefab": {"objects": [{"historical": True}]},
                 "nodes": [{"spriteFrame": {"uuid": "old-frame", "nativeUrl": "", "texture": {
                     "uuid": "texture", "nativeUrl": "library/texture.png"}}}]}
        (refs / "Test.state.json").write_text(json.dumps(state), encoding="utf-8")
        before = {p: p.read_bytes() for p in atlas.iterdir()}
        frame = {"uuid": "old-frame"} if include_frame else {"uuid": "different-frame"}
        blobs = {"Sheet.png.meta": b'{"uuid":"texture"}', "Sheet.png": b"historical pixels",
                 "Sheet.plist.meta": json.dumps({"uuid": "atlas", "subMetas": {"frame": frame}}).encode(),
                 "Sheet.plist": b"historical frame layout"}

        def fake_svn(command, **kwargs):
            self.assertIn("--non-interactive", command)
            if command[1] == "info":
                data = b"https://example.invalid/svn/project/trunk" if "url" in command else b"12345"
            else:
                self.assertEqual(command[2:4], ["-r", "12345"])
                data = blobs[command[-2].rsplit("/", 1)[-1]]
            return SimpleNamespace(returncode=0, stdout=data, stderr=b"")

        argv = ["restore", "--repo-root", str(repo), "--reference-root", str(refs),
                "--output-root", str(repo / "forbidden" if unsafe_output else output), "--only", "Test"]
        with patch("sys.argv", argv), patch.object(restore.subprocess, "run", side_effect=fake_svn) as svn:
            if unsafe_output:
                with self.assertRaises(SystemExit):
                    restore.main()
                svn.assert_not_called()
                self.assertFalse((repo / "forbidden").exists())
                return
            code = restore.main()
        self.assertEqual(before, {p: p.read_bytes() for p in atlas.iterdir()})
        report = json.loads((output / "restore.json").read_text())
        self.assertFalse(report["engineReplayVerified"])
        self.assertEqual(report["svnRevision"], "12345")
        self.assertEqual((output / "game/client/mui/UIAtlas2/Test/Sheet.png").read_bytes(), b"historical pixels")
        self.assertEqual(json.loads((Path(report["prefabRoot"]) / "Test.prefab").read_text()), [{"historical": True}])
        self.assertEqual(code, 0 if include_frame else 1)
        self.assertEqual(len(report["missing"]), 0 if include_frame else 1)

    def test_restore_uses_pinned_history_without_touching_source(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder)

    def test_unresolved_old_frame_fails_instead_of_synthesizing_metadata(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder, include_frame=False)

    def test_source_tree_cannot_be_output(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder, unsafe_output=True)


if __name__ == "__main__":
    unittest.main()
