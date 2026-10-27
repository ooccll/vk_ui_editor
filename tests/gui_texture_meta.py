"""Texture four-file import, identity preservation, rollback, and asset indexing."""
import argparse
import json
from pathlib import Path
import uuid

from PIL import Image
import gui_atlas_tools as atlas
from gui_ai_commands import command, values


def resource_files(png):
    ktx = png.with_suffix(".ktx")
    return [png, ktx, Path(str(png) + ".meta"), Path(str(ktx) + ".meta")]


def assert_folder_meta(folder):
    meta_path = Path(str(folder) + ".meta")
    assert meta_path.is_file(), meta_path
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    assert meta["ver"] == "1.1.3" and meta["importer"] == "folder"
    assert isinstance(meta["uuid"], str) and meta["uuid"]
    identity = uuid.UUID(meta["uuid"])
    assert identity.version == 4 and str(identity) == meta["uuid"], meta
    assert meta["subMetas"] == {} and meta["isBundle"] is False
    return meta


def assert_texture_meta(png, width, height, frame_size=None):
    files = resource_files(png)
    assert all(p.is_file() for p in files), files
    texture = json.loads(files[2].read_text(encoding="utf-8"))
    ktx = json.loads(files[3].read_text(encoding="utf-8"))
    frame = texture["subMetas"][png.stem]
    assert texture["importer"] == "texture" and texture["type"] == "sprite"
    assert (texture["width"], texture["height"]) == (width, height)
    assert frame["importer"] == "sprite-frame" and frame["rawTextureUuid"] == texture["uuid"]
    fw, fh = frame_size or (width, height)
    assert (frame["width"], frame["height"], frame["rawWidth"], frame["rawHeight"]) == (fw, fh, width, height)
    assert (frame["trimX"], frame["trimY"], frame["offsetX"], frame["offsetY"]) == (0, 0, (fw-width)/2, (height-fh)/2)
    assert ktx["importer"] == "asset" and isinstance(ktx["subMetas"], dict)
    identities = {texture["uuid"], frame["uuid"], ktx["uuid"]}
    assert len(identities) == 3
    for identity in identities:
        uuid.UUID(identity)
    return texture, ktx, identities


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=atlas.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    atlas.OUT = atlas.ROOT / "tests/out/gui_texture_meta" / uuid.uuid4().hex[:8]
    atlas.GAME = atlas.OUT / "中文工程"
    atlas.TOOLS = atlas.GAME / "tools/CocosCreator/project/Tools"
    atlas.PROJECT = atlas.TOOLS.parent
    atlas.MUI = atlas.GAME / "client/mui"
    atlas.SOURCE = atlas.OUT / "输入图片"
    atlas.PREFABS = atlas.PROJECT / "assets/Prefab"
    atlas.fixture()
    first, second = atlas.MUI / "Texture/Parent/First", atlas.MUI / "Texture/Second"
    first.mkdir(parents=True)
    second.mkdir()
    source = atlas.SOURCE / "红色.png"
    target = first / source.name

    def run(name, folder, inputs, overwrite=False, cancel=False):
        actions = [{"frame": 2, "op": "atlas-editor-open", "directory": str(folder)},
                   {"frame": 4, "op": "atlas-browser-wait"},
                   # Keep the transactional four-file import contract covered through
                   # the AI command; UI copying/conversion is tested separately.
                   {"frame": 10, "op": "atlas-command", "command": "atlas.import", "parameters": {
                       "path": str(folder), "inputs": [str(p) for p in inputs], "overwrite": overwrite}}]
        if cancel:
            actions.append({"frame": 23, "op": "atlas-cancel"})
        actions.append({"frame": 28, "op": "atlas-wait"})
        return atlas.run(exe, name, actions, frames=40)["atlas"]

    created = run("four_files", first, [source])
    assert created["result"]["ok"] and len(created["result"]["outputs"]) == 4
    original_png, original_ktx, original_ids = assert_texture_meta(target, 13, 9)
    folder_meta = assert_folder_meta(first)
    assert assert_folder_meta(first.parent)["uuid"] != folder_meta["uuid"]
    assert not (atlas.MUI / "Texture.meta").exists()
    folder_meta["customFolderSetting"] = {"keep": [1, 2]}
    folder_path = Path(str(first) + ".meta")
    folder_path.write_text(json.dumps(folder_meta, ensure_ascii=False), encoding="utf-8")
    folder_before = folder_path.read_bytes(), folder_path.stat().st_mtime_ns
    assert len(list(first.iterdir())) == 4
    repeated = run("repeat_keeps_uuids", first, [source], overwrite=True)
    assert repeated["result"]["ok"] and assert_texture_meta(target, 13, 9)[2] == original_ids
    assert "customFolderSetting" not in assert_folder_meta(first)
    assert assert_folder_meta(first)["uuid"] == folder_meta["uuid"]
    folder_before = folder_path.read_bytes(), folder_path.stat().st_mtime_ns
    run("healthy_folder_meta_not_rewritten", first, [source], overwrite=True)
    assert (folder_path.read_bytes(), folder_path.stat().st_mtime_ns) == folder_before

    source_meta = Path(str(source) + ".meta")
    source_meta.write_text(json.dumps(original_png), encoding="utf-8")
    source_before = source_meta.read_bytes()
    copied = run("new_target_does_not_copy_source_uuid", second, [source])
    assert copied["result"]["ok"]
    assert_folder_meta(second)
    assert not (assert_texture_meta(second / source.name, 13, 9)[2] & original_ids)
    assert source_meta.read_bytes() == source_before

    png_meta, ktx_meta = resource_files(target)[2:]
    original_png["filterMode"] = "point"
    original_png["projectSetting"] = {"keep": [1, 2]}
    frame = original_png["subMetas"][target.stem]
    frame.update(borderLeft=2, borderRight=3, borderTop=1, borderBottom=2, customField="keep")
    original_ktx["projectSetting"] = "keep"
    png_meta.write_text(json.dumps(original_png), encoding="utf-8")
    ktx_meta.write_text(json.dumps(original_ktx), encoding="utf-8")
    Image.new("RGBA", (25, 17), (10, 20, 150, 90)).save(source)
    updated = run("resize_keeps_existing_settings", first, [source], overwrite=True)
    assert updated["result"]["ok"]
    texture, ktx, ids = assert_texture_meta(target, 25, 17, frame_size=(13, 9))
    assert ids == original_ids and "projectSetting" not in texture and texture["filterMode"] == "point"
    assert "customField" not in texture["subMetas"][target.stem] and "projectSetting" not in ktx
    assert [texture["subMetas"][target.stem][k] for k in ("borderLeft", "borderRight", "borderTop", "borderBottom")] == [2, 3, 1, 2]

    ktx_meta.unlink()
    repaired = run("repair_missing_ktx_meta_in_place", first, [target], overwrite=True)
    assert repaired["result"]["ok"] and assert_texture_meta(target, 25, 17, frame_size=(13, 9))[2] == original_ids
    png_meta.unlink()
    repaired = run("repair_missing_png_meta_in_place", first, [target], overwrite=True)
    assert repaired["result"]["ok"]
    restored_png, restored_ktx, restored_ids = assert_texture_meta(target, 25, 17)
    assert restored_png["uuid"] == texture["uuid"] and restored_ktx["uuid"] == ktx["uuid"]
    assert restored_png["subMetas"][target.stem]["uuid"] != texture["subMetas"][target.stem]["uuid"]

    Image.new("RGBA", (31, 19), (200, 30, 90, 150)).save(source)
    before = atlas.digest(resource_files(target))
    with atlas.deny_replace(ktx_meta):
        failed = run("last_meta_failure_restores_all_four", first, [source], overwrite=True)
        assert failed["result"]["failed"] == 1 and not failed["result"]["ok"]
    assert atlas.digest(resource_files(target)) == before
    png_meta.unlink()
    before = atlas.digest(resource_files(target)[:2] + [ktx_meta])
    with atlas.deny_replace(ktx_meta):
        failed = run("last_meta_failure_removes_new_png_meta", first, [source], overwrite=True)
        assert failed["result"]["failed"] == 1
    assert not png_meta.exists() and atlas.digest(resource_files(target)[:2] + [ktx_meta]) == before

    png_meta.write_text("{broken JSON", encoding="utf-8")
    repaired = run("broken_meta_reimport", first, [target], overwrite=True)
    assert repaired["result"]["ok"] and assert_texture_meta(target, 25, 17)[0]["uuid"] == texture["uuid"]
    for bad_meta in (json.dumps({"uuid": 42, "subMetas": {}}),):
        png_meta.write_text(bad_meta, encoding="utf-8")
        before = atlas.digest(resource_files(target))
        failed = run("invalid_meta_keeps_all_files_" + str(len(bad_meta)), first, [source], overwrite=True)
        assert failed["result"]["failed"] == 1 and atlas.digest(resource_files(target)) == before
    png_meta.write_text(json.dumps(texture), encoding="utf-8")

    meta_only = atlas.MUI / "Texture/MetaOnly"
    meta_only.mkdir()
    orphan = meta_only / (source.name + ".meta")
    orphan.write_text(json.dumps(original_png), encoding="utf-8")
    pending = run("meta_only_requires_confirmation", meta_only, [source])
    assert pending["starts"] == 0 and len(list(meta_only.iterdir())) == 1

    big = atlas.SOURCE / source.name
    Image.new("RGBA", (1024, 1024), (40, 70, 130, 90)).save(big)
    before = atlas.digest(resource_files(target))
    cancelled = run("cancel_keeps_four_files", first, [big], overwrite=True, cancel=True)
    assert cancelled["result"]["cancelled"] and atlas.digest(resource_files(target)) == before

    # Use the real UUID resolver and image decoder, not a path-only PNG preview.
    frame_uuid = texture["subMetas"][target.stem]["uuid"]
    indexed = atlas.run(exe, "spriteframe_uuid_resolves", [
        {"frame": 3, "op": "ai-test-begin"}, command(8, "asset.preview", {"uuid": frame_uuid}),
        {"frame": 18, "op": "ai-test-end"},
    ], frames=25)
    result = values(indexed)[0]
    assert result["ok"] and (result["data"]["width"], result["data"]["height"]) == (13, 9), result
    # Keep a manually cropped frame and update its raw-size-dependent offset.
    cropped = json.loads(png_meta.read_text(encoding="utf-8"))
    cropped["subMetas"][target.stem].update(width=8, height=6, trimX=3, trimY=4, offsetX=-5.5, offsetY=1.5)
    png_meta.write_text(json.dumps(cropped), encoding="utf-8")
    Image.new("RGBA", (30, 20), (90, 20, 60, 100)).save(source)
    resized = run("preserve_custom_crop", first, [source], overwrite=True)
    assert resized["result"]["ok"]
    frame = json.loads(png_meta.read_text(encoding="utf-8"))["subMetas"][target.stem]
    assert (frame["width"], frame["height"], frame["trimX"], frame["trimY"]) == (8, 6, 3, 4)
    assert (frame["rawWidth"], frame["rawHeight"], frame["offsetX"], frame["offsetY"]) == (30, 20, -8, 3)
    before = atlas.digest(resource_files(target))
    Image.new("RGBA", (5, 5), (90, 20, 60, 100)).save(source)
    clipped = run("clamp_crop_to_new_image", first, [source], overwrite=True)
    assert clipped["result"]["ok"]
    frame = json.loads(png_meta.read_text(encoding="utf-8"))["subMetas"][target.stem]
    assert (frame["trimX"], frame["trimY"], frame["width"], frame["height"]) == (3, 4, 2, 1)
    meta = json.loads(png_meta.read_text(encoding="utf-8"))
    meta["subMetas"][target.stem]["trimType"] = "auto"
    png_meta.write_text(json.dumps(meta), encoding="utf-8")
    transparent = Image.new("RGBA", (9, 7), (0, 0, 0, 0))
    transparent.putpixel((3, 2), (255, 0, 0, 255))
    transparent.putpixel((7, 5), (255, 0, 0, 255))
    transparent.save(source)
    automatic = run("auto_trim_uses_incoming_png", first, [source], overwrite=True)
    assert automatic["result"]["ok"]
    frame = json.loads(png_meta.read_text(encoding="utf-8"))["subMetas"][target.stem]
    assert (frame["trimX"], frame["trimY"], frame["width"], frame["height"], frame["offsetX"], frame["offsetY"]) == (3, 2, 5, 4, 1, -0.5)
    print("All Texture META checks passed.", atlas.OUT, flush=True)


if __name__ == "__main__":
    main()
