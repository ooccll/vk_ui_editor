"""Strict historical engine comparison. Does not rewrite references or assets.

The native test probe renders sourcePrefab.objects with the production GPU code.
Reference pixels and observed node states are comparison-only. Current assets
are not certified as historical: an independent Creator replay must also match.
"""
import argparse
import hashlib
import json
import os
import subprocess
from collections import Counter
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]


def sha256(path):
    with Path(path).open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def compare_png(reference, candidate):
    if not candidate.is_file():
        return {"status": "missing", "exact": False}
    with Image.open(reference) as source, Image.open(candidate) as output:
        a = np.asarray(source.convert("RGBA"), dtype=np.int16)
        b = np.asarray(output.convert("RGBA"), dtype=np.int16)
    if a.shape != b.shape:
        return {"status": "size-mismatch", "exact": False,
                "referenceShape": list(a.shape), "candidateShape": list(b.shape)}
    delta = np.abs(a-b)
    mismatch = np.any(delta != 0, axis=2)
    ys, xs = np.where(mismatch)
    return {"status": "compared", "exact": not bool(mismatch.any()),
            "mismatchPixels": int(mismatch.sum()), "maxChannelDifference": int(delta.max()),
            "rgbaMae": float(delta.mean()),
            "differenceBounds": [int(xs.min()), int(ys.min()), int(xs.max())+1, int(ys.max())+1]
            if xs.size else None}


def semantic_differences(state):
    """Inventory only; flags and observed visibility never alter rendering."""
    objects = state["sourcePrefab"]["objects"]
    observed = {str(n.get("sourceId")): n for n in state.get("nodes", [])}
    differences = []
    for index, component in enumerate(objects):
        if component.get("__type__") != "cc.SpriteExt":
            continue
        x, y = bool(component.get("flippedX", False)), bool(component.get("flippedY", False))
        if not (x or y):
            continue
        node_id = (component.get("node") or {}).get("__id__")
        node = observed.get(str(node_id), {})
        differences.append({"kind": "game-sprite-ext-flip", "componentIndex": index, "nodeId": node_id,
                            "path": node.get("path"), "activeInReference": node.get("activeInHierarchy"),
                            "enabled": component.get("_enabled", True), "flippedX": x, "flippedY": y})
    return differences


def inspect_case(reference_root, prefab_root, relative):
    png = reference_root / relative
    snapshot = png.with_suffix(".state.json")
    state = json.loads(snapshot.read_text(encoding="utf-8-sig"))
    if state.get("schema") != "prefab-static-node-state":
        raise ValueError(f"Unexpected snapshot schema: {snapshot}")
    if state.get("observation", {}).get("policy") != "static-builtins":
        raise ValueError(f"Unsupported observation policy: {snapshot}")
    source = state["sourcePrefab"]
    if not isinstance(source.get("objects"), list) or not source.get("sha256"):
        raise ValueError(f"Missing historical source: {snapshot}")
    with Image.open(png) as image:
        if image.size != (state["width"], state["height"]):
            raise ValueError(f"PNG/snapshot size mismatch: {snapshot}")
    current = prefab_root / relative.with_suffix(".prefab")
    current_hash = sha256(current) if current.is_file() else None
    return {"relative": relative.as_posix(), "snapshot": str(snapshot.resolve()),
            "resourcePrefab": str(current.resolve()), "referenceSha256": sha256(png),
            "snapshotSha256": sha256(snapshot), "historicalSourceSha256": source["sha256"],
            "currentSourceSha256": current_hash,
            "sourceStatus": "missing" if current_hash is None else
            "matches" if current_hash == source["sha256"] else "changed",
            "engine": state.get("engine", {}), "exporter": state.get("exporter", {}),
            "generatedAt": state.get("generatedAt"),
            "historicalAssetsVerified": False, "semanticDifferences": semantic_differences(state)}


def strict_pass(cases, expected_count):
    return bool(cases) and len(cases) == expected_count and all(
        (c.get("probe", {}).get("status") == "rendered" or
         (c.get("probe", {}).get("status") == "missing-resources"
          and c.get("resourceAudit", {}).get("historicallyUnbound")
          and c.get("resourceAudit", {}).get("unexpected") == []))
        and c.get("gpu", {}).get("exact") is True
        and not c.get("semanticDifferences")
        and c.get("engineReplay", {}).get("exact") is True
        and c.get("engineReplay", {}).get("verified") is True for c in cases)


def audit_unresolved_resources(state, probe):
    """Comparison-only audit; never change the candidate tree or asset index."""
    bindings = {}
    objects = state["sourcePrefab"]["objects"]
    for node in state.get("nodes", []):
        for component in node.get("components", []):
            index = component.get("sourceObjectIndex")
            if not isinstance(index, int) or not 0 <= index < len(objects):
                continue
            uuid = (objects[index].get("_spriteFrame") or {}).get("__uuid__")
            if uuid:
                bindings.setdefault(uuid, []).append("spriteFrame" in component and component["spriteFrame"] is None)
    unresolved = sorted({d.get("details", {}).get("uuid") for d in probe.get("diagnostics", [])
                         if d.get("code") == "sprite-frame-unresolved" and d.get("details", {}).get("uuid")})
    known = [uuid for uuid in unresolved if uuid in bindings and all(bindings[uuid])]
    unexpected = [uuid for uuid in unresolved if uuid not in known]
    # A count without UUID diagnostics cannot be certified by this audit.
    if probe.get("missingSpriteFrames", 0) and not unresolved:
        unexpected.append("missing-uuid-diagnostics")
    return {"historicallyUnbound": known, "unexpected": unexpected}


def verify_engine_replay(root, reference_root, record):
    if root is None:
        return {"status": "not-verified", "exact": False, "verified": False}
    result = compare_png(reference_root / record["relative"], root / record["relative"])
    proof = root / (record["relative"] + ".verification.json")
    if not proof.is_file():
        proof = root / "verification.json"
    verification = json.loads(proof.read_text(encoding="utf-8")) if proof.is_file() else {}
    result["verified"] = bool(verification.get("exactReplay") and verification.get("engineFingerprintsMatch")
        and verification.get("relative") == record["relative"]
        and verification.get("referenceSha256") == record["referenceSha256"]
        and verification.get("snapshotSha256") == record["snapshotSha256"]
        and verification.get("exporterSnapshotSha256") == record["exporter"].get("snapshotSha256"))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference-root", type=Path, default=Path("M:/png"))
    parser.add_argument("--prefab-root", type=Path,
                        default=Path("G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab"))
    parser.add_argument("--output-root", type=Path, required=True)
    parser.add_argument("--probe", type=Path, default=ROOT / "gui_imgui/build/gpu_engine_probe.exe")
    parser.add_argument("--engine-replay-root", type=Path)
    parser.add_argument("--driver", choices=("hardware", "warp"), default="hardware")
    parser.add_argument("--adapter", type=int, default=-1, help="Explicit DXGI hardware adapter index; -1 uses the system default")
    parser.add_argument("--text-backend", choices=("freetype", "native", "skia", "cocos"), default="freetype")
    parser.add_argument("--audit-only", action="store_true")
    parser.add_argument("--dump-text", action="store_true", help="Dump candidate Label canvases for diagnosis")
    parser.add_argument("--only", action="append", default=[])
    parser.add_argument("--limit", type=int)
    parser.add_argument("--timeout", type=float, default=3600)
    args = parser.parse_args()
    if args.adapter < -1 or (args.adapter >= 0 and args.driver != "hardware"):
        parser.error("adapter must be -1 or a hardware adapter index")
    reference_root = args.reference_root.resolve()
    output_root = args.output_root.resolve()
    # Outputs must never be placed inside the reference set or source project.
    asset_root = next((p for p in [args.prefab_root.resolve(), *args.prefab_root.resolve().parents]
                       if p.name.lower() == "assets"), args.prefab_root.resolve())
    for protected in (reference_root, asset_root):
        if output_root == protected or protected in output_root.parents:
            parser.error("output-root must be outside references and source assets")
    if output_root.exists() and any(output_root.iterdir()):
        parser.error("output-root must be new or empty")
    all_relatives = sorted(p.relative_to(reference_root) for p in reference_root.rglob("*.png"))
    wanted = {s.replace("\\", "/").removesuffix(".prefab").removesuffix(".png") for s in args.only}
    relatives = [p for p in all_relatives if not wanted or p.with_suffix("").as_posix() in wanted]
    if args.limit is not None:
        if args.limit <= 0:
            parser.error("limit must be positive")
        relatives = relatives[:args.limit]
    if not relatives:
        parser.error("No reference cases selected")
    cases = []
    for relative in relatives:
        try:
            record = inspect_case(reference_root, args.prefab_root, relative)
        except (OSError, ValueError, KeyError) as error:
            record = {"relative": relative.as_posix(), "sourceStatus": "invalid", "error": str(error)}
        cases.append(record)
    output_root.mkdir(parents=True, exist_ok=True)
    manifest = {"driver": args.driver, "adapter": args.adapter, "textBackend": args.text_backend, "dumpText": args.dump_text,
                "results": str(output_root / "probe.jsonl"), "cases": []}
    for record in cases:
        if record["sourceStatus"] != "invalid":
            candidate = output_root / "gpu" / record["relative"]
            candidate.parent.mkdir(parents=True, exist_ok=True)
            manifest["cases"].append({**record, "output": str(candidate)})
    write_json(output_root / "manifest.json", manifest)
    process_status = "audit-only"
    if not args.audit_only:
        environment = dict(os.environ)
        environment.pop("PIPELINE_CENTER_BOUNDS", None)
        # Make the explicit Skia comparison independent of working directory.
        if args.text_backend in ("skia", "cocos"):
            environment["PREFAB_PREVIEW_SKIA_DLL"] = str(ROOT / "third_party/skia/libSkiaSharp.dll")
        try:
            completed = subprocess.run([str(args.probe.resolve()), str(output_root / "manifest.json")],
                                       timeout=args.timeout, env=environment)
            process_status = completed.returncode
        except (OSError, subprocess.TimeoutExpired) as error:
            process_status = str(error)
        results_path = output_root / "probe.jsonl"
        by_relative = {}
        if results_path.is_file():
            for line in results_path.read_text(encoding="utf-8").splitlines():
                try:
                    item = json.loads(line); by_relative[item["relative"]] = item
                except (ValueError, KeyError):
                    continue  # interrupted final record is reported as missing
        for record in cases:
            rel = record["relative"]
            record["probe"] = by_relative.get(rel, {"status": "missing"})
            if record["sourceStatus"] != "invalid":
                state = json.loads(Path(record["snapshot"]).read_text(encoding="utf-8-sig"))
                record["resourceAudit"] = audit_unresolved_resources(state, record["probe"])
            for key, root in (("gpu", output_root / "gpu"), ("engineReplay", args.engine_replay_root)):
                try:
                    record[key] = (verify_engine_replay(root, reference_root, record) if key == "engineReplay"
                                   else compare_png(reference_root / rel, root / rel))
                except (OSError, ValueError) as error:
                    record[key] = {"status": "invalid", "exact": False, "error": str(error)}
    passed = strict_pass(cases, len(all_relatives)) and process_status in (0, 1)
    exceptions = [c for c in cases if c.get("semanticDifferences")]
    ordinary = [c for c in cases if not c.get("semanticDifferences")]
    summary = {"selected": len(cases), "referenceCount": len(all_relatives),
               "sourceStatus": dict(Counter(c["sourceStatus"] for c in cases)),
               "gpuExact": sum(c.get("gpu", {}).get("exact", False) for c in cases),
               "engineReplayExact": sum(c.get("engineReplay", {}).get("exact", False) and
                                        c.get("engineReplay", {}).get("verified", False) for c in cases),
               "semanticDifferenceCases": len(exceptions),
               "casesOutsideSemanticDifferences": len(ordinary),
               "gpuExactOutsideSemanticDifferences": sum(c.get("gpu", {}).get("exact", False) for c in ordinary),
               "probeStatus": process_status, "strictPass": passed}
    write_json(output_root / "report.json", {"summary": summary, "cases": cases})
    write_json(output_root / "semantic-differences.json", {
        "policy": "Preserve game-side SpriteExt flips; historical Creator did not render them. Raw pixel differences remain recorded.",
        "cases": [{"relative": c["relative"], "nodes": c["semanticDifferences"], "gpu": c.get("gpu")} for c in exceptions]})
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    # Audit success means valid input metadata, never completed GPU acceptance.
    return (0 if all(c["sourceStatus"] != "invalid" for c in cases) else 1) if args.audit_only else (0 if passed else 1)


if __name__ == "__main__":
    raise SystemExit(main())
