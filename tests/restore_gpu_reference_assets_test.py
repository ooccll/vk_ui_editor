import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import restore_gpu_reference_assets as restore


class HistoricalRestoreTest(unittest.TestCase):
    def run_restore(self, folder, include_frame=True, unsafe_output=False, changed_texture_uuid=False,
                    runtime_texture_uuid=False, wrong_geometry=False, builtin=False):
        root = Path(folder)
        repo, refs, output = root / "source", root / "references", root / "output"
        atlas = repo / "client/mui/UIAtlas2/Test"
        atlas.mkdir(parents=True); refs.mkdir()
        current = {"Sheet.png.meta": {"uuid": "changed-texture" if changed_texture_uuid else "texture"},
                   "Sheet.plist.meta": {"uuid": "atlas", "subMetas": {}}}
        for name, data in current.items():
            (atlas / name).write_text(json.dumps(data), encoding="utf-8")
        (atlas / "Sheet.png").write_bytes(b"current pixels")
        (atlas / "Sheet.plist").write_bytes(b"current frame layout")
        state = {"schema": "prefab-static-node-state", "generatedAt": "2026-09-27T03:33:58Z",
                 "prefabUuid": "prefab", "sourcePrefab": {"objects": [{"historical": True}]},
                 "nodes": [{"spriteFrame": {"uuid": "old-frame", "name": "UIAtlas2_Test_Sheet_frame", "nativeUrl": "",
                     "rect": {"x": 0, "y": 0, "width": 1, "height": 1}, "originalSize": {"width": 1, "height": 1},
                     "offset": {"x": 0, "y": 0}, "rotated": False, "insets": {"left": 0, "right": 0, "top": 0, "bottom": 0},
                     "texture": {"uuid": "runtime-texture" if runtime_texture_uuid else "texture", "nativeUrl": "library/texture.png"}}}]}
        (refs / "Test.state.json").write_text(json.dumps(state), encoding="utf-8")
        before = {p: p.read_bytes() for p in atlas.iterdir()}
        frame = {"uuid": "old-frame"} if include_frame else {"uuid": "different-frame"}
        frame.update(rawTextureUuid="texture", trimX=0, trimY=0, width=2 if wrong_geometry else 1,
                     height=1, rawWidth=1, rawHeight=1, offsetX=0, offsetY=0, rotated=False)
        blobs = {"Sheet.png.meta": b'{"uuid":"texture"}', "Sheet.png": b"historical pixels",
                 "Sheet.plist.meta": json.dumps({"uuid": "atlas", "subMetas": {"frame": frame}}).encode(),
                 "Sheet.plist": b"historical frame layout"}
        builtin_root = root / "creator-default-assets"
        if builtin:
            builtin_root.mkdir()
            builtin_frame = {**frame, "uuid": "builtin-frame", "rawTextureUuid": "builtin-texture"}
            (builtin_root / "panel.png.meta").write_text(json.dumps({"uuid": "builtin-texture", "subMetas": {"panel": builtin_frame}}))
            (builtin_root / "panel.png").write_bytes(b"original creator builtin pixels")
            asset = json.loads(json.dumps(state["nodes"][0]["spriteFrame"]))
            asset.update(uuid="builtin-frame", name="panel", texture={"uuid": "builtin-texture", "nativeUrl": "library/panel.png"})
            state["nodes"].append({"spriteFrame": asset})
            (refs / "Test.state.json").write_text(json.dumps(state), encoding="utf-8")

        def fake_svn(command, **kwargs):
            self.assertIn("--non-interactive", command)
            if command[1] == "info":
                data = b"https://example.invalid/svn/project/trunk" if "url" in command else b"12345"
            elif command[1] == "list":
                data = b'<lists><list><entry kind="file"><name>Test/Sheet.plist.meta</name></entry></list></lists>'
            else:
                self.assertEqual(command[2:4], ["-r", "12345"])
                data = blobs[command[-2].rsplit("/", 1)[-1].split("@", 1)[0]]
            return SimpleNamespace(returncode=0, stdout=data, stderr=b"")

        argv = ["restore", "--repo-root", str(repo), "--reference-root", str(refs),
                "--output-root", str(repo / "forbidden" if unsafe_output else output), "--only", "Test",
                "--builtin-root", str(builtin_root)]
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
        restored_png = output / "game/client/mui/UIAtlas2/Test/Sheet.png"
        if wrong_geometry:
            self.assertFalse(restored_png.exists())
        else:
            self.assertEqual(restored_png.read_bytes(), b"historical pixels")
        self.assertEqual(json.loads((Path(report["prefabRoot"]) / "Test.prefab").read_text()), [{"historical": True}])
        self.assertEqual(code, 0 if include_frame and not wrong_geometry else 1)
        self.assertEqual(len(report["missing"]), 2 if wrong_geometry else 0 if include_frame else 1)
        if runtime_texture_uuid and not wrong_geometry:
            self.assertEqual(len(report["textureIdentityDifferences"]), 1)
        if builtin:
            self.assertEqual((output / "game/client/mui/Texture/__creator_builtin/panel.png").read_bytes(),
                             b"original creator builtin pixels")
            self.assertEqual(sum(f.get("sourceKind") == "creator-builtin" for f in report["files"]), 2)

    def test_creator_builtins_are_real_files_with_recorded_provenance(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder, builtin=True)

    def test_restore_uses_pinned_history_without_touching_source(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder)

    def test_unresolved_old_frame_fails_instead_of_synthesizing_metadata(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder, include_frame=False)

    def test_source_tree_cannot_be_output(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder, unsafe_output=True)

    def test_changed_texture_uuid_is_located_in_historical_atlas(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder, changed_texture_uuid=True)

    def test_runtime_texture_identity_requires_matching_serialized_frames(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder, runtime_texture_uuid=True)

    def test_runtime_texture_identity_cannot_override_changed_frame_geometry(self):
        with tempfile.TemporaryDirectory() as folder:
            self.run_restore(folder, runtime_texture_uuid=True, wrong_geometry=True)


if __name__ == "__main__":
    unittest.main()
