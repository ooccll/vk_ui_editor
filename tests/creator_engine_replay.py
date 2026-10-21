"""Run the original Creator exporter only in an isolated historical restore."""
import argparse
import json
import os
import shutil
import subprocess
import uuid
from pathlib import Path

from gpu_engine_baseline import compare_png, sha256, write_json


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--restore-root", type=Path, required=True)
    parser.add_argument("--reference-root", type=Path, default=Path("M:/png"))
    parser.add_argument("--creator", type=Path, default=Path("C:/ProgramData/cocos/editors/Creator/2.4.9/CocosCreator.exe"))
    parser.add_argument("--engine", type=Path, default=Path("G:/HD/sword3-products/tools/CocosCreator/engine"))
    parser.add_argument("--exporter", type=Path, default=Path("G:/HD/sword3-products/tools/CocosCreator/project/packages/prefab-png-exporter"))
    args = parser.parse_args()
    base = args.restore_root.resolve()
    restored = json.loads((base / "restore.json").read_text(encoding="utf-8"))
    if restored.get("error") or restored.get("missing"):
        parser.error("Restore has unresolved resources")
    prefab_root = Path(restored["prefabRoot"]).resolve()
    project = base / "game/tools/CocosCreator/project"
    if prefab_root != project / "assets/Prefab":
        parser.error("Restore manifest must point to its own isolated project")
    for protected in (args.reference_root.resolve(), args.engine.resolve(), args.exporter.resolve(), args.creator.resolve().parent):
        if protected == base or protected in base.parents:
            parser.error("Restore root must be outside engine, exporter, application and references")
    # Do not silently replay with already modified restoration inputs.
    for record in restored["files"]:
        file = (base / "game" / record["path"]).resolve()
        if base not in file.parents or sha256(file) != record["sha256"]:
            parser.error("Restored input hash mismatch: " + record["path"])
    snapshot = Path(restored["snapshot"]).resolve()
    state = json.loads(snapshot.read_text(encoding="utf-8-sig"))
    if sha256(snapshot) != restored["snapshotSha256"]:
        parser.error("Snapshot changed since restoration")
    reference_root = args.reference_root.resolve()
    relative = snapshot.relative_to(reference_root).as_posix().removesuffix(".state.json")
    replay_root = base / "engine-replay"
    if replay_root.exists():
        parser.error("Replay already exists; use a fresh historical restore")
    replay_root.mkdir()
    for folder in ("settings", "local", "packages"):
        (project / folder).mkdir(exist_ok=True)
    write_json(project / "project.json", {"engine": "cocos-creator-js", "packages": "packages",
               "name": "HistoricalGpuReplay", "id": str(uuid.uuid4()), "version": "2.4.9", "isNew": False})
    write_json(project / "settings/project.json", {"group-list": ["default"], "collision-matrix": [[True]],
               "design-resolution-width": state["width"], "design-resolution-height": state["height"],
               "fit-width": True, "fit-height": True, "excluded-modules": [], "migrate-history": ["cloud-function"]})
    write_json(project / "local/settings.json", {"use-global-engine-setting": False,
               "use-default-js-engine": False, "js-engine-path": str(args.engine.resolve()), "use-default-cpp-engine": True})
    for name in ("UIAtlas2", "Texture"):
        source = base / "game/client/mui" / name
        if source.exists():
            shutil.copytree(source, project / "assets" / name)
    shutil.copytree(args.exporter, project / "packages/prefab-png-exporter",
                    ignore=shutil.ignore_patterns(".prefab-png-exporter-paths.json", "tests"))
    controller = project / "packages/replay-controller"
    controller.mkdir()
    write_json(controller / "package.json", {"name": "replay-controller", "version": "1.0.0", "main": "main.js"})
    shutil.copyfile(Path(__file__).with_name("creator_replay_controller.js"), controller / "main.js")
    output_png = replay_root / (relative + ".png")
    output_png.parent.mkdir(parents=True, exist_ok=True)
    output_state = output_png.with_suffix(".state.json")
    request = {"prefabUuid": state["prefabUuid"], "prefabPath": str(prefab_root / (relative + ".prefab")),
               "rawPath": str(replay_root / "pixels.rgba"), "statePath": str(output_state),
               "outputPng": str(output_png), "result": str(replay_root / "result.json"),
               "width": state["width"], "height": state["height"]}
    write_json(replay_root / "request.json", request)
    environment = dict(os.environ)
    environment.pop("ELECTRON_RUN_AS_NODE", None)
    environment["GPU_REPLAY_REQUEST"] = str(replay_root / "request.json")
    with (replay_root / "stdout.log").open("wb") as stdout, (replay_root / "stderr.log").open("wb") as stderr:
        process = subprocess.Popen([str(args.creator), "--path", str(project), "--nologin", "--logfile", str(replay_root / "creator.log")],
                                   env=environment, stdout=stdout, stderr=stderr, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            exit_code = process.wait(timeout=150)
        except subprocess.TimeoutExpired:
            subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"], capture_output=True, timeout=15)
            exit_code = "timeout"
    fingerprint_matches = False
    if output_state.is_file():
        generated = json.loads(output_state.read_text(encoding="utf-8-sig"))
        fingerprint_matches = generated.get("engine") == state.get("engine")
    comparison = compare_png(reference_root / (relative + ".png"), output_png)
    result = {"exitCode": exit_code, "engineFingerprintsMatch": fingerprint_matches, "pixels": comparison,
              "exactReplay": exit_code == 0 and fingerprint_matches and comparison["exact"],
              "replayRoot": str(replay_root), "creatorSha256": sha256(args.creator),
              "exporterSnapshotSha256": sha256(args.exporter / "static-snapshot.js")}
    write_json(replay_root / "verification.json", result)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if result["exactReplay"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
