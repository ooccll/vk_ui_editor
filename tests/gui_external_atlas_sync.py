"""External PLIST/PNG writes import Creator metadata through the real GUI watcher."""
import argparse
import json
from pathlib import Path
import plistlib
import shutil
import uuid

from gui_resource_refresh import ROOT, SPRITE, TEXTURE, setup, action, wait, run, checkpoints
from gui_workspace_tabs import click


def layout(path, added=False):
    frame = {"frame": "{{32,0},{32,32}}" if added else "{{0,0},{32,32}}",
             "offset": "{0,0}", "rotated": False, "sourceSize": "{32,32}"}
    frames = {"Original": frame}
    if added:
        frames["New"] = {**frame, "frame": "{{0,0},{32,32}}"}
    path.write_bytes(plistlib.dumps({"frames": frames, "metadata": {"size": "{64,32}"}}))


def fixture(folder):
    project, png, meta_path, meta = setup(folder, linked=True)
    meta["uuid"] = "40000000-0000-4000-8000-000000000001"
    meta["subMetas"]["Original"]["borderLeft"] = 3
    meta_path.write_text(json.dumps(meta), encoding="utf-8")
    # An existing texture identity belongs in PNG META. Creator does not infer
    # a missing PNG identity from a stale rawTextureUuid in the atlas META.
    png.with_suffix('.png.meta').write_text(json.dumps({
        'uuid': TEXTURE, 'importer': 'texture', 'type': 'raw', 'subMetas': {}}), encoding='utf-8')
    layout(png.with_suffix(".plist"))
    game_json = png.with_suffix(".json")
    game_json.write_bytes(b"original game JSON")
    index = png.parent / "UISpriteNameToFileTab.lua"
    index.write_bytes(b"original game index")
    return project, png, meta_path, meta, game_json, index


def external_repack(exe, folder, renderer):
    project, png, meta_path, old_meta, game_json, index = fixture(folder)
    new_plist, removed_plist = folder / "added.plist", folder / "removed.plist"
    layout(new_plist, added=True)
    layout(removed_plist)
    original_png = folder / "original.png"
    shutil.copyfile(png, original_png)
    actions = [action(1, "wait-directory-refresh", atlasMetaSyncs=1),
               action(2, "new-tab", path=str(project / "assets/Prefab/Two.prefab")),
               action(3, "wait-workspace-ready", tab=2), action(6, "inspect", id=1),
               action(8, "set", id=1, path="/_name", value="未保存"), action(10, "tree-checkpoint"),
               *click(12, "2:/_spriteFrame:choose"), wait(15, 0, "asset-choice:" + SPRITE),
               action(16, "external-copy", source=str(new_plist), path=str(png.with_suffix(".plist"))),
               action(17, "external-copy", source=str(original_png), path=str(png)),
               action(18, "wait-directory-refresh", atlasMetaSyncs=2, spriteNames=["New"]),
               action(20, "layout-checkpoint"), action(21, "tree-checkpoint"),
               *click(23, "reference-close"),
               action(27, "activate-tab", tab=1), action(30, "tree-checkpoint"),
               action(31, "activate-tab", tab=2),
               action(34, "external-copy", source=str(removed_plist), path=str(png.with_suffix(".plist"))),
               action(35, "wait-directory-refresh", atlasMetaSyncs=3),
               action(38, "tree-checkpoint"), action(39, "directory-checkpoint"),
               action(40, "wait", ms=1200), action(41, "wait-directory-refresh", atlasMetaSyncs=3),
               action(42, "directory-checkpoint")]
    data = run(exe, folder, project, actions, renderer)
    before, added, other, removed = checkpoints(data)
    picker = next(e['propertyLabels'] for e in data['events'] if e['op'] == 'layout-checkpoint')
    new_ids = [key.removeprefix('asset-frame-name:') for key, value in picker.items()
               if key.startswith('asset-frame-name:') and value == 'New']
    assert len(new_ids) == 1 and uuid.UUID(new_ids[0]).version == 4, new_ids
    assert before["imageHash"] != added["imageHash"] == other["imageHash"]
    assert removed["imageHash"] == before["imageHash"]
    assert before["document"] == added["document"] == removed["document"]
    assert removed["dirty"] and data["canUndo"]
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    assert list(meta["subMetas"]) == ["Original"]
    assert meta["uuid"] == old_meta["uuid"] and meta["rawTextureUuid"] == TEXTURE
    assert meta["subMetas"]["Original"]["uuid"] == SPRITE
    assert meta["subMetas"]["Original"]["borderLeft"] == 3
    checks = [e for e in data["events"] if e["op"] == "directory-checkpoint"]
    assert checks[0]["atlasMetaSyncs"] == checks[1]["atlasMetaSyncs"] == 3
    assert checks[0]["resourceRefreshes"] == checks[1]["resourceRefreshes"]
    assert game_json.read_bytes() == b"original game JSON" and index.read_bytes() == b"original game index"


def startup(exe, folder):
    project, png, meta_path, old_meta, game_json, index = fixture(folder)
    layout(png.with_suffix(".plist"), added=True)
    data = run(exe, folder, project, [action(1, "wait-directory-refresh", atlasMetaSyncs=1),
        action(3, "inspect", id=1),
        *click(5, "2:/_spriteFrame:choose"),
        action(8, "wait-directory-refresh", atlasMetaSyncs=1, spriteNames=["New"]),
        action(11, "directory-checkpoint")])
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    assert len(meta["subMetas"]) == 2 and meta["subMetas"]["Original"]["trimX"] == 32
    assert meta["subMetas"]["Original"]["uuid"] == SPRITE
    assert uuid.UUID(meta['subMetas']['New']['uuid']).version == 4
    assert 'asset-choice:' + meta['subMetas']['New']['uuid'] in data['controls']
    assert data["events"][-1]["atlasMetaSyncs"] == 1
    before = {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in (meta_path, png.with_suffix(".png.meta"))}
    restarted = run(exe, folder / "restart", project, [wait(1, 0), action(4, "directory-checkpoint")])
    restart_check = [e for e in restarted["events"] if e["op"] == "directory-checkpoint"][-1]
    assert restart_check["atlasCacheHits"] >= 1 and restart_check["atlasChecked"] == 0, restart_check
    assert before == {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in before}
    assert game_json.read_bytes() == b"original game JSON" and index.read_bytes() == b"original game index"


def cangyun_copy(exe, folder, source):
    project, png, meta_path, _, game_json, index = fixture(folder)
    for extension in (".png", ".plist", ".plist.meta", ".png.meta"):
        shutil.copyfile(source.with_suffix(extension), png.with_suffix(extension))
    original = json.loads(meta_path.read_text(encoding="utf-8"))
    # Bind to a real existing sprite so the GUI must also render the corrected crop.
    for prefab in (project / "assets/Prefab").glob("*.prefab"):
        doc = json.loads(prefab.read_text(encoding="utf-8"))
        doc[2]["_spriteFrame"]["__uuid__"] = original["subMetas"]["UIAtlas2_SkillDX_EnergyBar_CangYun_bar_bg.png"]["uuid"]
        prefab.write_text(json.dumps(doc), encoding="utf-8")
    run(exe, folder, project, [wait(1, 0), action(3, "inspect", id=1),
        *click(5, "2:/_spriteFrame:choose"), action(9, "tree-checkpoint")])
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    assert len(meta["subMetas"]) == 9 and meta["size"] == {"width": 496, "height": 60}
    for name, entry in original["subMetas"].items():
        assert meta["subMetas"][name]["uuid"] == entry["uuid"]
    assert all("UIAtlas2_SkillDX_EnergyBar_CangYun_" + name + ".png" in meta["subMetas"] for name in ("Fury1", "Fury2"))
    assert game_json.read_bytes() == b"original game JSON" and index.read_bytes() == b"original game index"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--cangyun", type=Path, help="Copy this atlas base into the isolated fixture")
    args = parser.parse_args()
    out = ROOT / "tests/out/gui_external_atlas_sync" / uuid.uuid4().hex[:12]
    for renderer in ("gpu", "cpu"):
        external_repack(args.exe.resolve(), out / renderer, renderer)
        print("PASS external repack, live picker, deletion, unsaved state, no feedback loop", renderer, flush=True)
    startup(args.exe.resolve(), out / "startup")
    print("PASS offline repack imported at startup; second launch writes nothing", flush=True)
    if args.cangyun:
        cangyun_copy(args.exe.resolve(), out / "cangyun", args.cangyun)
        print("PASS isolated CangYun: 9 frames, 496x60, existing UUIDs preserved", flush=True)
    print("Reports:", out)


if __name__ == "__main__":
    main()
