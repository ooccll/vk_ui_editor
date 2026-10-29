"""Atlas pack META parity: four file META files, folder META, UUID and rollback."""
import argparse
import json
import os
from pathlib import Path
import shutil
import uuid
import winreg

from PIL import Image
import gui_atlas_tools as atlas
from atlas_registry import preserve as preserve_atlas_registration, select_fixture


def atlas_registration():
    commands = {}
    for prefix in (r"Directory\shell", r"Directory\Background\shell", r"SystemFileAssociations\.png\shell"):
        key = prefix + r"\Jx3KMUIGenAtlas\command"
        with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, key) as handle:
            commands[key] = winreg.QueryValueEx(handle, "")[0]
    return commands


def folder_meta(folder):
    assert folder.is_dir(), folder
    meta_path = Path(str(folder) + ".meta")
    assert meta_path.is_file(), meta_path
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    assert meta["ver"] == "1.1.3" and meta["importer"] == "folder", meta
    assert isinstance(meta["uuid"], str) and meta["uuid"]
    assert meta["isBundle"] is False and meta["bundleName"] == "" and meta["priority"] == 1
    for name in ("compressionType", "optimizeHotUpdate", "inlineSpriteFrames", "isRemoteBundle", "subMetas"):
        assert meta[name] == {}, (name, meta[name])
    identity = uuid.UUID(meta["uuid"])
    assert identity.version == 4 and str(identity) == meta["uuid"], meta
    return meta, meta_path


def file_metas(base):
    return {ext: Path(str(base) + ext) for ext in (".png.meta", ".plist.meta", ".json.meta", ".ktx.meta")}


def assert_pack_metas(base, width, height):
    metas = file_metas(base)
    assert all(path.is_file() for path in metas.values()), metas
    png = json.loads(metas[".png.meta"].read_text(encoding="utf-8"))
    plist = json.loads(metas[".plist.meta"].read_text(encoding="utf-8"))
    js = json.loads(metas[".json.meta"].read_text(encoding="utf-8"))
    ktx = json.loads(metas[".ktx.meta"].read_text(encoding="utf-8"))
    assert png["ver"] == "2.3.7" and png["importer"] == "texture" and png["type"] == "raw"
    assert (png["width"], png["height"]) == (width, height)
    assert png["wrapMode"] == "clamp" and png["filterMode"] == "bilinear"
    assert png["premultiplyAlpha"] is False and png["genMipmaps"] is False
    assert png["packable"] is True and png["platformSettings"] == {} and png["subMetas"] == {}
    assert plist["ver"] == "1.2.6" and plist["importer"] == "asset" and plist["type"] == "Texture Packer"
    assert plist["rawTextureUuid"] == png["uuid"]
    assert plist["size"] == {"width": width, "height": height}
    assert js["ver"] == "1.0.2" and js["importer"] == "json" and js["subMetas"] == {}
    assert ktx["ver"] == "1.0.3" and ktx["importer"] == "asset" and ktx["subMetas"] == {}
    identities = [png["uuid"], plist["uuid"], js["uuid"], ktx["uuid"]]
    assert len(set(identities)) == 4, identities
    for value in identities:
        uuid.UUID(value)
    entries = json.loads(Path(str(base) + ".json").read_text(encoding="utf-8"))
    assert set(plist["subMetas"]) == {entry["name"] for entry in entries}
    for name, frame in plist["subMetas"].items():
        assert frame["importer"] == "sprite-frame" and frame["rawTextureUuid"] == png["uuid"]
        uuid.UUID(frame["uuid"])
    return png, plist, js, ktx


def cancel_pack(exe, name, setup, stage, env=None, browser=False):
    actions = [setup]
    if browser:
        actions.append({"frame": 4, "op": "atlas-browser-wait"})
    actions += [
        {"frame": 6, "op": "atlas-cancel-at-stage", "stage": stage},
        {"frame": 10, "op": "atlas-start", "overwrite": True},
        {"frame": 16, "op": "atlas-wait"},
        {"frame": 18, "op": "atlas-checkpoint", "label": "cancelled"},
        # Exercise another UI action after future.get() has delivered cancellation.
        atlas.setup(20, atlas.MUI / "Resource", name="StillResponsive"),
    ]
    report = atlas.run(exe, name, actions, frames=26, env=env)
    state = next(event["atlas"] for event in report["events"] if event.get("label") == "cancelled")
    assert state["starts"] == 1 and not state["busy"], state
    result = state["result"]
    assert not result["ok"] and result["cancelled"] and result["error"] == "任务已取消", result
    atlas.assert_pack_progress(state, complete=False)
    assert result["completed"] == 0 and result["outputs"] == [], result
    assert report["atlas"]["name"] == "StillResponsive", report["atlas"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=atlas.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    atlas.OUT = atlas.ROOT / "tests/out/gui_atlas_pack_meta" / uuid.uuid4().hex[:8]
    atlas.GAME = atlas.OUT / "中文工程"
    atlas.TOOLS = atlas.GAME / "tools/CocosCreator/project/Tools"
    atlas.PROJECT = atlas.TOOLS.parent
    atlas.MUI = atlas.GAME / "client/mui"
    atlas.SOURCE = atlas.OUT / "输入图片"
    atlas.PREFABS = atlas.PROJECT / "assets/Prefab"
    atlas.fixture()

    # A different (valid) shell registration must not disable this project's 1/2 atlas.
    source_preview = atlas.PROJECT / "UIAtlas2/1/2"
    source_preview.mkdir(parents=True)
    for source in (atlas.SOURCE / "红色.png", atlas.SOURCE / "绿色.png", atlas.SOURCE / "子目录/蓝色.png"):
        shutil.copyfile(source, source_preview / source.name)
    registration_before = atlas_registration()
    preview = atlas.run(exe, "current_project_over_registered_project", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(source_preview)},
        {"frame": 4, "op": "atlas-browser-wait"},
    ], frames=12, env={"PREFAB_PREVIEW_ATLAS_TOOLS": ""})["atlas"]
    assert preview["canStart"] and preview["starts"] == 0 and preview["inventory"]["count"] == 3, preview
    assert preview["preview"]["ok"], preview
    assert Path(preview["preview"]["targets"][0]) == atlas.MUI / "UIAtlas2/1/2.png", preview
    assert atlas_registration() == registration_before, "read-only preview changed shell registration"

    output = atlas.MUI / "UIAtlas2/测试"
    packed = atlas.backend(exe, "normal_pack_meta", atlas.setup(2, output, name="图集"))
    assert packed["result"]["ok"], packed
    atlas.assert_pack_progress(packed)
    base = output / "图集"
    png, plist, js, ktx = assert_pack_metas(base, 39, 22)
    folder = folder_meta(output)
    assert not (atlas.MUI / "UIAtlas2.meta").exists()
    original_ids = {key: json.loads(path.read_text(encoding="utf-8"))["uuid"] for key, path in file_metas(base).items()}

    # Repacking keeps identities/borders and removes fields unknown to Creator.
    png["customTextureField"] = {"keep": [1, 2]}
    png_path = file_metas(base)[".png.meta"]
    png_path.write_text(json.dumps(png, ensure_ascii=False), encoding="utf-8")
    plist_path = file_metas(base)[".plist.meta"]
    frame_name = next(iter(plist["subMetas"]))
    plist["subMetas"][frame_name].update(borderLeft=2, borderRight=3, borderTop=1, borderBottom=2, customFrame="keep")
    plist["customAtlasField"] = "keep"
    plist_path.write_text(json.dumps(plist, ensure_ascii=False), encoding="utf-8")
    js["customJsonField"] = "keep"
    file_metas(base)[".json.meta"].write_text(json.dumps(js, ensure_ascii=False), encoding="utf-8")
    ktx["customKtxField"] = "keep"
    file_metas(base)[".ktx.meta"].write_text(json.dumps(ktx, ensure_ascii=False), encoding="utf-8")
    repeated = atlas.backend(exe, "repack_preserves_meta", atlas.setup(2, output, name="图集"), overwrite=True)
    assert repeated["result"]["ok"], repeated
    atlas.assert_pack_progress(repeated)
    repeated_png, repeated_plist, repeated_js, repeated_ktx = assert_pack_metas(base, 39, 22)
    assert {key: value["uuid"] for key, value in
            ((".png.meta", repeated_png), (".plist.meta", repeated_plist),
             (".json.meta", repeated_js), (".ktx.meta", repeated_ktx))} == original_ids
    assert "customTextureField" not in repeated_png
    assert "customAtlasField" not in repeated_plist and "customJsonField" not in repeated_js and "customKtxField" not in repeated_ktx
    frame = repeated_plist["subMetas"][frame_name]
    assert [frame[key] for key in ("borderLeft", "borderRight", "borderTop", "borderBottom")] == [2, 3, 1, 2]
    assert "customFrame" not in frame
    entries = json.loads(Path(str(base) + ".json").read_text(encoding="utf-8"))
    center = next(entry["centerRect"] for entry in entries if entry["name"] == frame_name)
    assert center == {"x": 2, "y": 1, "w": frame["width"] - 5, "h": frame["height"] - 3}, center
    # JSON output follows the repository/Cocos tab indentation and has no trailing newline.
    raw_json = Path(str(base) + ".json").read_bytes()
    assert b"\n\t" in raw_json and not raw_json.endswith(b"\n")

    tracked = [base.with_suffix(ext) for ext in (".png", ".plist", ".json", ".ktx")] + list(file_metas(base).values()) + [
        atlas.MUI / "Lua/Tab/UISpriteNameToFileTab.lua", folder[1]]
    before = atlas.digest(tracked)
    cancel_pack(exe, "normal_meta_cancel", atlas.setup(2, output, name="图集"), "生成 Creator META")
    assert atlas.digest(tracked) == before
    cancel_pack(exe, "normal_validation_cancel", atlas.setup(2, output, name="图集"), "校验图集映射")
    assert atlas.digest(tracked) == before
    with atlas.deny_replace(file_metas(base)[".ktx.meta"]):
        failed = atlas.backend(exe, "meta_publish_failure_rollback", atlas.setup(2, output, name="图集"), overwrite=True)
        assert not failed["result"]["ok"] and "无法发布" in failed["result"]["error"], failed
    assert atlas.digest(tracked) == before
    file_metas(base)[".plist.meta"].write_text("{broken", encoding="utf-8")
    before = atlas.digest(tracked)
    repaired = atlas.backend(exe, "broken_plist_meta_reimport", atlas.setup(2, output, name="图集"), overwrite=True)
    assert repaired["result"]["ok"], repaired
    assert json.loads(file_metas(base)[".plist.meta"].read_text(encoding="utf-8"))["uuid"] == original_ids[".plist.meta"]

    # A new output category has no folder META yet; packing creates it for Creator.
    category = atlas.MUI / "UIAtlas2/新类别/子类别"
    category.mkdir(parents=True)
    nested = atlas.backend(exe, "new_category_folder_meta", atlas.setup(2, category, name="嵌套图集"))
    assert nested["result"]["ok"], nested
    assert_pack_metas(category / "嵌套图集", 39, 22)
    assert folder_meta(category)[0]["uuid"] != folder_meta(category.parent)[0]["uuid"]

    # Resource is runtime data, not a Creator assets root: no file or folder META.
    resource = atlas.MUI / "Resource"
    resource_pack = atlas.backend(exe, "resource_pack_without_meta", atlas.setup(2, resource, name="资源图集"))
    assert resource_pack["result"]["ok"], resource_pack
    for suffix in (".png.meta", ".plist.meta", ".json.meta", ".ktx.meta", ".meta"):
        assert not (resource / ("资源图集" + suffix)).exists(), suffix
    assert not (atlas.MUI / "Resource.meta").exists()

    # GUI right-click path: isolated Tools copy so AtlasPacker resolves the fixture paths.
    right_tools = atlas.PROJECT / "RightClickTools"
    (right_tools / "TexUnpacker").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(atlas.REAL_TOOLS / "TexUnpacker/AtlasPacker.exe", right_tools / "TexUnpacker/AtlasPacker.exe")
    atlas.junction(right_tools / "TexturePacker", atlas.REAL_TOOLS / "TexturePacker")
    atlas.junction(right_tools / "Astcenc", atlas.REAL_TOOLS / "Astcenc")
    (right_tools / "SpriteNameToFile").mkdir(exist_ok=True)
    shutil.copyfile(atlas.REAL_TOOLS / "SpriteNameToFile/SpriteNameToFile.exe",
                    right_tools / "SpriteNameToFile/SpriteNameToFile.exe")
    (right_tools / "SpriteNameToFile/SpriteNameToFile.ini").write_text(
        "../../../../../client/mui/Lua/Tab\n../../../../../client/mui/UIAtlas2\n../../../../../client/mui/Resource\n",
        encoding="utf-8")
    select_fixture(right_tools)
    source_dir = atlas.PROJECT / "UIAtlas2/右键源/右键图集"
    source_dir.mkdir(parents=True)
    shutil.copyfile(atlas.SOURCE / "红色.png", source_dir / "红色.png")
    shutil.copyfile(atlas.SOURCE / "绿色.png", source_dir / "绿色.png")
    report = atlas.run(exe, "rightclick_pack_meta", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(source_dir)},
        {"frame": 4, "op": "atlas-browser-wait"},
        {"frame": 10, "op": "atlas-start"},
        {"frame": 16, "op": "atlas-wait"},
    ], frames=22, env={"PREFAB_PREVIEW_ATLAS_TOOLS": str(right_tools)})
    right = report["atlas"]
    assert right["result"]["ok"], right["result"]
    atlas.assert_pack_progress(right)
    assert right['result']['completed'] == 2, right['result']
    right_base = atlas.MUI / "UIAtlas2/右键源/右键图集"
    with Image.open(right_base.with_suffix(".png")) as image:
        assert_pack_metas(right_base, *image.size)
    folder_meta(atlas.MUI / "UIAtlas2/右键源")
    expected = {right_base.with_suffix(ext).name for ext in (".png", ".plist", ".json", ".ktx")}
    expected |= {Path(str(right_base) + ext).name for ext in (".png.meta", ".plist.meta", ".json.meta", ".ktx.meta")}
    assert {path.name for path in right_base.parent.iterdir() if path.is_file()} >= expected

    # The external packer has overwritten the old atlas and index by this stage.
    # Changed input proves cancellation must restore actual bytes, not just report it.
    right_files = [right_base.with_suffix(ext) for ext in (".png", ".plist", ".json", ".ktx")]
    right_files += list(file_metas(right_base).values()) + [atlas.MUI / "Lua/Tab/UISpriteNameToFileTab.lua"]
    before = atlas.digest(right_files)
    Image.new("RGBA", (29, 17), (80, 30, 200, 170)).save(source_dir / "红色.png")
    cancel_pack(exe, "rightclick_meta_cancel_rollback",
                {"frame": 2, "op": "atlas-editor-open", "directory": str(source_dir)},
                "生成图集 JSON", env={"PREFAB_PREVIEW_ATLAS_TOOLS": str(right_tools)}, browser=True)
    assert atlas.digest(right_files) == before
    cancel_pack(exe, "rightclick_validation_cancel_rollback",
                {"frame": 2, "op": "atlas-editor-open", "directory": str(source_dir)},
                "校验图集映射", env={"PREFAB_PREVIEW_ATLAS_TOOLS": str(right_tools)}, browser=True)
    assert atlas.digest(right_files) == before
    resumed = atlas.run(exe, "rightclick_after_cancel", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(source_dir)},
        {"frame": 4, "op": "atlas-browser-wait"},
        {"frame": 10, "op": "atlas-start", "overwrite": True},
        {"frame": 16, "op": "atlas-wait"},
    ], frames=22, env={"PREFAB_PREVIEW_ATLAS_TOOLS": str(right_tools)})
    assert resumed["atlas"]["result"]["ok"], resumed["atlas"]
    atlas.assert_pack_progress(resumed['atlas'])
    assert atlas.digest(right_files)[str(right_base.with_suffix(".png"))] != before[str(right_base.with_suffix(".png"))]

    print("All atlas pack META checks passed.", atlas.OUT, flush=True)


if __name__ == "__main__":
    with preserve_atlas_registration():
        main()
