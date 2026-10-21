"""Restore snapshot-observed textures/fonts from SVN into an isolated test tree.

This does not certify pixel reproducibility: original-engine replay is still
required. It never updates the working copy, source assets, or reference PNGs.
"""
import argparse
import hashlib
import json
import shutil
import subprocess
from pathlib import Path
from urllib.parse import quote

from gpu_engine_baseline import write_json


def observed_assets(value, output):
    if isinstance(value, dict):
        if value.get("uuid") and "nativeUrl" in value:
            output[value["uuid"]] = value
        for child in value.values():
            observed_assets(child, output)
    elif isinstance(value, list):
        for child in value:
            observed_assets(child, output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference-root", type=Path, default=Path("M:/png"))
    parser.add_argument("--repo-root", type=Path, default=Path("G:/HD/sword3-products"))
    parser.add_argument("--output-root", type=Path, required=True)
    parser.add_argument("--only", required=True, help="One relative prefab, without extension")
    parser.add_argument("--svn", default="C:/Program Files/TortoiseSVN/bin/svn.exe")
    args = parser.parse_args()
    output = args.output_root.resolve()
    source_root = args.repo_root.resolve()
    reference_root = args.reference_root.resolve()
    for protected in (source_root, reference_root):
        if output == protected or protected in output.parents:
            parser.error("Output must be outside source working copy and references")
    if output.exists() and any(output.iterdir()):
        parser.error("Output must be new or empty")
    relative = Path(args.only.replace("\\", "/")).with_suffix(".prefab")
    if relative.is_absolute() or ".." in relative.parts:
        parser.error("only must be a relative prefab path")
    snapshot = reference_root / relative.with_suffix(".state.json")
    state = json.loads(snapshot.read_text(encoding="utf-8-sig"))
    if state.get("schema") != "prefab-static-node-state" or not isinstance(state.get("sourcePrefab", {}).get("objects"), list):
        parser.error("Invalid historical snapshot")
    revision = "{" + state["generatedAt"] + "}"

    def svn(*arguments):
        result = subprocess.run([args.svn, *arguments, "--non-interactive"], capture_output=True, timeout=60)
        if result.returncode:
            raise RuntimeError(result.stderr.decode("utf-8", errors="replace").strip())
        return result.stdout

    repository_url = svn("info", "--show-item", "url", str(source_root)).decode("utf-8").strip().rstrip("/")
    # Resolve the operative revision once; subsequent commands cannot drift if
    # the server receives commits while this restore is running.
    operative_revision = svn("info", "--show-item", "revision", "-r", revision, repository_url).decode("utf-8").strip()
    assets = {}
    observed_assets(state["nodes"], assets)
    # Current metadata is only a UUID -> candidate pathname locator. Its pixels
    # and fields are never copied into the historical output.
    paths = {}
    for folder in ("UIAtlas2", "Texture", "Fonts"):
        for meta in (source_root / "client/mui" / folder).rglob("*.meta"):
            try:
                data = json.loads(meta.read_text(encoding="utf-8-sig"))
                if data.get("uuid"):
                    paths[data["uuid"]] = meta
            except (OSError, ValueError):
                continue
    output.mkdir(parents=True)
    manifest = {"snapshot": str(snapshot), "snapshotSha256": hashlib.sha256(snapshot.read_bytes()).hexdigest(),
                "generatedAt": state["generatedAt"], "svnRevision": operative_revision,
                "repositoryUrl": repository_url, "files": [], "missing": [], "engineReplayVerified": False}
    downloaded = {}

    def restore(path):
        rel = path.relative_to(source_root)
        if rel.as_posix() in downloaded:
            return downloaded[rel.as_posix()]
        url = repository_url + "/" + quote(rel.as_posix(), safe="/")
        data = svn("cat", "-r", operative_revision, url)
        target = output / "game" / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        downloaded[rel.as_posix()] = target
        manifest["files"].append({"path": rel.as_posix(), "sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)})
        return target

    try:
        for uuid, asset in assets.items():
            # Sprite frames are restored with their texture's atlas metadata.
            if asset.get("texture") or not asset.get("nativeUrl"):
                continue
            meta = paths.get(uuid)
            if meta is None:
                manifest["missing"].append({"uuid": uuid, "reason": "current-path-unknown", "asset": asset})
                continue
            old_meta = restore(meta)
            restored_uuid = json.loads(old_meta.read_text(encoding="utf-8-sig")).get("uuid")
            if restored_uuid != uuid:
                manifest["missing"].append({"uuid": uuid, "reason": "historical-uuid-mismatch", "path": str(meta)})
                continue
            data_path = meta.with_suffix("")
            restored = restore(data_path)
            if data_path.suffix.lower() == ".png" and data_path.with_suffix(".plist.meta").is_file():
                restore(data_path.with_suffix(".plist.meta"))
                restore(data_path.with_suffix(".plist"))
            if "Fonts" in data_path.parts:
                font_relative = data_path.relative_to(source_root / "client/mui/Fonts")
                target = output / "game/tools/CocosCreator/project/assets/Fonts" / font_relative
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(restored, target)
                shutil.copyfile(old_meta, Path(str(target) + ".meta"))
        # Verify frame UUIDs in the downloaded atlas metadata instead of creating
        # replacement metadata from the snapshot's observed sprite rectangles.
        restored_frames = set()
        for rel, target in downloaded.items():
            if rel.endswith(".meta"):
                data = json.loads(target.read_text(encoding="utf-8-sig"))
                restored_frames.update(v.get("uuid") for v in data.get("subMetas", {}).values() if isinstance(v, dict))
        for uuid, asset in assets.items():
            if asset.get("texture") and uuid not in restored_frames:
                manifest["missing"].append({"uuid": uuid, "reason": "historical-frame-unresolved", "asset": asset})
        prefab = output / "game/tools/CocosCreator/project/assets/Prefab" / relative
        write_json(prefab, state["sourcePrefab"]["objects"])
        write_json(Path(str(prefab) + ".meta"), {"ver": "1.2.5", "uuid": state["prefabUuid"], "importer": "prefab", "subMetas": {}})
        manifest["prefabRoot"] = str(prefab.parents[len(relative.parts)-1])
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as error:
        manifest["error"] = str(error)
    write_json(output / "restore.json", manifest)
    print(json.dumps({"files": len(manifest["files"]), "missing": len(manifest["missing"]),
                      "svnRevision": operative_revision, "error": manifest.get("error"),
                      "prefabRoot": manifest.get("prefabRoot")}, ensure_ascii=False))
    return 1 if manifest.get("error") or manifest["missing"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
