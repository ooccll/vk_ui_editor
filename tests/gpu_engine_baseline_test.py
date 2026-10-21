"""Failure/acceptance checks for strict historical comparisons."""
import json
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

from gpu_engine_baseline import compare_png, inspect_case, sha256, strict_pass, verify_engine_replay, audit_unresolved_resources, semantic_differences


class StrictBaselineTest(unittest.TestCase):
    def test_game_sprite_flip_is_listed_without_masking_pixel_results(self):
        state = {"sourcePrefab": {"objects": [
            {"__type__": "cc.SpriteExt", "node": {"__id__": 3}, "flippedX": True},
            {"__type__": "cc.SpriteExt", "node": {"__id__": 4}, "flippedY": True, "_enabled": False},
            {"__type__": "cc.SpriteExt", "flippedX": False, "flippedY": False}]},
            "nodes": [{"sourceId": "3", "path": "Root/Icon", "activeInHierarchy": True}]}
        before = json.dumps(state)
        exceptions = semantic_differences(state)
        self.assertEqual(len(exceptions), 2)
        self.assertEqual(exceptions[0]["path"], "Root/Icon")
        self.assertFalse(exceptions[1]["enabled"])
        self.assertEqual(json.dumps(state), before)
        record = {"probe": {"status": "rendered"}, "gpu": {"exact": True},
                  "engineReplay": {"exact": True, "verified": True}, "semanticDifferences": exceptions}
        self.assertFalse(strict_pass([record], 1))

    def test_every_rgba_channel_counts_even_when_transparent(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            reference = root / "reference.png"
            candidate = root / "candidate.png"
            a = np.zeros((2, 3, 4), dtype=np.uint8)
            Image.fromarray(a).save(reference)
            Image.fromarray(a).save(candidate)
            self.assertTrue(compare_png(reference, candidate)["exact"])
            for channel in range(4):
                changed = a.copy(); changed[1, 2, channel] = 1
                Image.fromarray(changed).save(candidate)
                result = compare_png(reference, candidate)
                self.assertFalse(result["exact"])
                self.assertEqual(result["mismatchPixels"], 1)
                self.assertEqual(result["differenceBounds"], [2, 1, 3, 2])
            Image.fromarray(np.zeros((3, 2, 4), dtype=np.uint8)).save(candidate)
            self.assertEqual(compare_png(reference, candidate)["status"], "size-mismatch")

    def test_partial_empty_or_unverified_runs_never_pass(self):
        complete = {"probe": {"status": "rendered"}, "gpu": {"exact": True},
                    "engineReplay": {"exact": True, "verified": True}}
        self.assertTrue(strict_pass([complete], 1))
        self.assertFalse(strict_pass([], 0))
        self.assertFalse(strict_pass([complete], 2))
        for field in ("probe", "gpu", "engineReplay"):
            self.assertFalse(strict_pass([{k: v for k, v in complete.items() if k != field}], 1))
        self.assertFalse(strict_pass([{**complete, "probe": {"status": "missing-resources"}}], 1))
        self.assertFalse(strict_pass([{**complete, "engineReplay": {"exact": True}}], 1))

    def test_identical_png_requires_matching_replay_provenance(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            refs, replay = root / "refs", root / "replay"
            refs.mkdir(); replay.mkdir()
            for directory in (refs, replay):
                Image.new("RGBA", (2, 2)).save(directory / "Test.png")
            record = {"relative": "Test.png", "referenceSha256": sha256(refs / "Test.png"),
                      "snapshotSha256": "snapshot", "exporter": {"snapshotSha256": "old-exporter"}}
            self.assertFalse(verify_engine_replay(replay, refs, record)["verified"])
            proof = {**record, "exactReplay": True, "engineFingerprintsMatch": True, "exporterSnapshotSha256": "old-exporter"}
            (replay / "verification.json").write_text(json.dumps(proof))
            self.assertTrue(verify_engine_replay(replay, refs, record)["verified"])
            proof["exporterSnapshotSha256"] = "new-exporter"
            (replay / "verification.json").write_text(json.dumps(proof))
            self.assertFalse(verify_engine_replay(replay, refs, record)["verified"])

    def test_historical_null_bindings_are_audited_without_changing_inputs(self):
        state = {"sourcePrefab": {"objects": [{"_spriteFrame": {"__uuid__": "absent"}},
                                               {"_spriteFrame": {"__uuid__": "present"}}]},
                 "nodes": [{"components": [{"sourceObjectIndex": 0, "spriteFrame": None},
                                            {"sourceObjectIndex": 1, "spriteFrame": {"uuid": "present"}}]}]}
        def diagnostic(uuid):
            return {"code": "sprite-frame-unresolved", "details": {"uuid": uuid}}
        before = json.dumps(state)
        probe = {"status": "missing-resources", "missingSpriteFrames": 1, "diagnostics": [diagnostic("absent")]}
        audit = audit_unresolved_resources(state, probe)
        complete = {"probe": probe, "resourceAudit": audit, "gpu": {"exact": True},
                    "engineReplay": {"exact": True, "verified": True}}
        self.assertTrue(strict_pass([complete], 1))
        self.assertEqual(json.dumps(state), before)
        probe["diagnostics"].append(diagnostic("present"));probe["missingSpriteFrames"] = 2
        complete["resourceAudit"] = audit_unresolved_resources(state, probe)
        self.assertFalse(strict_pass([complete], 1))
        self.assertEqual(complete["resourceAudit"]["unexpected"], ["present"])

    def test_historical_objects_survive_current_prefab_changes(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            refs, prefabs = root / "references", root / "prefabs"
            refs.mkdir(); prefabs.mkdir()
            current = prefabs / "Test.prefab"
            current.write_text('[{"__type__":"cc.Prefab"}]', encoding="utf-8")
            original_hash = sha256(current)
            snapshot = refs / "Test.state.json"
            document = {"schema": "prefab-static-node-state", "width": 3, "height": 2,
                        "observation": {"policy": "static-builtins"},
                        "sourcePrefab": {"sha256": original_hash, "objects": [{"old": True}]}}
            snapshot.write_text(json.dumps(document), encoding="utf-8")
            Image.fromarray(np.zeros((2, 3, 4), dtype=np.uint8)).save(refs / "Test.png")
            self.assertEqual(inspect_case(refs, prefabs, Path("Test.png"))["sourceStatus"], "matches")
            current.write_text('[{"new":true}]', encoding="utf-8")
            result = inspect_case(refs, prefabs, Path("Test.png"))
            self.assertEqual(result["sourceStatus"], "changed")
            self.assertEqual(result["historicalSourceSha256"], original_hash)
            self.assertFalse(result["historicalAssetsVerified"])
            self.assertEqual(json.loads(snapshot.read_text())["sourcePrefab"]["objects"], [{"old": True}])
            document["observation"]["policy"] = "live-game"
            snapshot.write_text(json.dumps(document), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "observation policy"):
                inspect_case(refs, prefabs, Path("Test.png"))


if __name__ == "__main__":
    unittest.main()
