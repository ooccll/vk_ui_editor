"""External resource writes become visible without refresh commands or restarts.

Predicate waits keep drawing real frames while the directory monitor debounces.
All fixtures, including directory junction targets, live below tests/out.
"""
import argparse
import copy
import json
from pathlib import Path
import subprocess
import uuid

from PIL import Image
from gui_inspector_edit import node, ref, text_edit
from gui_workspace_tabs import click
from gui_atlas_tools import junction

ROOT = Path(__file__).resolve().parents[1]
SPRITE = "20000000-0000-4000-8000-000000000001"
NEW_SPRITE = "20000000-0000-4000-8000-000000000002"
TEXTURE = "30000000-0000-4000-8000-000000000001"


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def action(frame, op, **kw):
    return {"frame": frame, "op": op, **kw}


def wait(frame, revision, *controls):
    return action(frame, "wait-directory-refresh", resourceRefreshes=revision, controls=list(controls))


def setup(folder, linked=False, external=False):
    project = folder / "repo/tools/CocosCreator/中文工程" if external else folder / "中文工程"
    prefabs = project / "assets/Prefab"
    prefabs.mkdir(parents=True)
    images = folder / "repo/client/mui/Texture" if external else project / "assets/Texture"
    if linked:
        images = folder / "游戏图集"
        images.mkdir(parents=True)
        junction(project / "assets/UIAtlas2", images)
    else:
        images.mkdir(parents=True)
    png = images / "Original.png"
    pixels = Image.new("RGBA", (64, 32), (220, 20, 40, 255))
    pixels.paste((20, 220, 40, 255), (32, 0, 64, 32))
    pixels.save(png)
    Image.new("RGBA", (64, 32), (40, 20, 220, 255)).save(folder / "Replacement.png")
    meta = {"uuid": TEXTURE, "importer": "texture", "rawTextureUuid": TEXTURE,
            "subMetas": {"Original": {"uuid": SPRITE, "rawTextureUuid": TEXTURE,
                "trimX": 0, "trimY": 0, "width": 32, "height": 32,
                "rawWidth": 32, "rawHeight": 32, "rotated": False,
                "borderLeft": 0, "borderRight": 0, "borderTop": 0, "borderBottom": 0}}}
    meta_path = png.with_suffix(".plist.meta" if linked else ".png.meta")
    write(meta_path, meta)
    document = [{"__type__": "cc.Prefab", "data": ref(1)}, node("Root", components=(2,)),
                {"__type__": "cc.Sprite", "node": ref(1), "_enabled": True,
                 "_spriteFrame": {"__uuid__": SPRITE}, "_type": 0, "_sizeMode": 0,
                 "_isTrimmedMode": True}]
    for name in ("One", "Two"):
        write(prefabs / (name + ".prefab"), document)
    return project, png, meta_path, meta


def run(exe, folder, project, actions, renderer="gpu"):
    script, report = folder / "actions.json", folder / "report.json"
    write(script, sorted(actions, key=lambda a: a["frame"]))
    command = [str(exe), "--prefab-root", str(project / "assets/Prefab"), "--no-state", "--no-auto-index",
               "--open", str(project / "assets/Prefab/One.prefab"), "--preview-renderer", renderer,
               "--shot", str(folder / "screen.png"), "--shot-frames", str(max(a["frame"] for a in actions) + 10),
               "--edit-script", str(script), "--edit-report", str(report)]
    process = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
    (folder / "process.log").write_bytes(process.stdout)
    assert process.returncode == 0 and report.exists(), (folder, process.returncode, process.stdout.decode(errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    assert not [e for e in data["events"] if e.get("error")], data["events"]
    return data


def checkpoints(data):
    return [e for e in data["events"] if e["op"] == "tree-checkpoint"]


def replacement_and_metadata(exe, folder, renderer):
    project, png, meta_path, meta = setup(folder, linked=True)
    changed = copy.deepcopy(meta)
    changed["subMetas"]["Original"].update(trimX=32, borderLeft=5)
    actions = [wait(1, 1), action(2, "new-tab", path=str(project / "assets/Prefab/Two.prefab")),
               action(3, "wait-workspace-ready", tab=2), action(6, "inspect", id=1),
               action(8, "set", id=1, path="/_name", value="未保存"),
               action(10, "view", zoom=1.25, x=13, y=19), action(12, "tree-checkpoint"),
               action(13, "external-write", path=str(meta_path), document=changed),
               wait(14, 2), action(17, "tree-checkpoint"),
               action(18, "external-copy", source=str(folder / "Replacement.png"), path=str(png)),
               wait(19, 3), action(22, "tree-checkpoint"),
               action(23, "activate-tab", tab=1), action(26, "tree-checkpoint"),
               action(27, "activate-tab", tab=2), action(30, "tree-checkpoint")]
    result = run(exe, folder, project, actions, renderer)
    old, cropped, replaced, other, restored = checkpoints(result)
    assert old["imageHash"] != cropped["imageHash"] != replaced["imageHash"]
    assert replaced["imageHash"] == other["imageHash"] == restored["imageHash"]
    for sample in (old, cropped, replaced, restored):
        assert sample["dirty"] and sample["document"][1]["_name"] == "未保存"
        assert sample["tree"]["selected"] == 1
    assert result["canUndo"]
    assert result["zoom"] == 1.25 and result["pan"] == [13, 19]
    assert json.loads((project / "assets/Prefab/One.prefab").read_text(encoding="utf-8"))[1]["_name"] == "Root"


def new_resource_in_open_picker(exe, folder, external=False):
    project, png, _, meta = setup(folder, external=external)
    added = png.with_name("新增图片.png")
    added_meta = str(added) + (".META" if external else ".meta")
    new_meta = copy.deepcopy(meta)
    new_meta["uuid"] = "30000000-0000-4000-8000-000000000002"
    new_meta["subMetas"] = {"新增图片": {**meta["subMetas"]["Original"], "uuid": NEW_SPRITE,
                                    "rawTextureUuid": new_meta["uuid"]}}
    actions = [wait(1, 1), action(3, "inspect", id=1), action(5, "tree-checkpoint"),
               *click(7, "2:/_spriteFrame:choose"), wait(10, 1, "asset-choice:" + SPRITE),
               # PNG and metadata arrive separately; neither operation calls a refresh API.
               action(11, "external-copy", source=str(folder / "Replacement.png"), path=str(added)),
               wait(12, 2), action(13, "external-write", path=added_meta, document=new_meta),
               wait(14, 3), *click(17, "atlas-choice:all"),
               wait(20, 3, "asset-choice:" + NEW_SPRITE),
               *click(22, "asset-choice:" + NEW_SPRITE), *click(26, "reference-confirm"),
               action(30, "tree-checkpoint"),
               action(31, "external-remove", path=added_meta), wait(32, 4),
               action(35, "tree-checkpoint"),
               action(36, "external-write", path=added_meta, document=new_meta), wait(37, 5),
               action(40, "tree-checkpoint")]
    result = run(exe, folder, project, actions)
    old, added_frame, removed_frame, restored_frame = checkpoints(result)
    assert added_frame["document"][2]["_spriteFrame"]["__uuid__"] == NEW_SPRITE
    assert old["imageHash"] != added_frame["imageHash"] != removed_frame["imageHash"]
    assert restored_frame["imageHash"] == added_frame["imageHash"]
    assert result["dirty"] and result["canUndo"]


def picker_metadata(exe, folder, draft):
    project, _, meta_path, meta = setup(folder)
    changed = copy.deepcopy(meta)
    changed["subMetas"]["Original"]["borderLeft"] = 4
    prefix = "reference-nine-slice-"
    actions = [wait(1, 1), action(3, "inspect", id=1), *click(5, "2:/_spriteFrame:choose"),
               wait(8, 1, "asset-choice:" + SPRITE), *click(10, prefix + "toggle")]
    if draft:
        actions += text_edit(14, prefix + "left", "7")
    actions += [action(24, "external-write", path=str(meta_path), document=changed),
                wait(25, 2, prefix + "left"), action(28, "directory-checkpoint")]
    result = run(exe, folder, project, actions)
    picker = result["picker"]
    assert picker["open"] and picker["pending"]["__uuid__"] == SPRITE
    assert picker["nineSliceDirty"] == draft
    assert picker["nineSliceLeft"] == (7 if draft else 4)
    assert not result["dirty"]
    assert json.loads(meta_path.read_text(encoding="utf-8")) == changed


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    out = ROOT / "tests/out/gui_resource_refresh" / uuid.uuid4().hex[:12]
    for renderer in ("gpu", "cpu"):
        folder = out / renderer
        replacement_and_metadata(args.exe.resolve(), folder, renderer)
        print("PASS live junction metadata/texture and unsaved editing", renderer, flush=True)
    new_resource_in_open_picker(args.exe.resolve(), out / "picker")
    print("PASS new PNG/meta visible and usable in an open picker; remove/restore", flush=True)
    new_resource_in_open_picker(args.exe.resolve(), out / "external", external=True)
    print("PASS external client/mui/Texture without assets junction and uppercase META", flush=True)
    for draft in (False, True):
        picker_metadata(args.exe.resolve(), out / ("draft" if draft else "clean"), draft)
        print("PASS open picker reloads clean nine-slice metadata and preserves drafts", draft, flush=True)
    print("Reports:", out)


if __name__ == "__main__":
    main()
