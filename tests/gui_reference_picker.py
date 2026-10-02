"""Verify the sprite browser through real ImGui input and screenshot pixels."""
import argparse
import json
from pathlib import Path
import uuid
from PIL import Image, ImageChops, ImageDraw
import gui_inspector_edit as ui


def key(frame, name):
    return [{"frame": frame, "op": "key", "key": name, "down": True},
            {"frame": frame + 1, "op": "key", "key": name, "down": False}]


def hover(target, start, end):
    return [{"frame": frame, "op": "hover", "target": target} for frame in range(start, end)]


def atlas_key(relative_name):
    return "atlas-choice:" + relative_name


def relative_source(path):
    return str(Path(path).relative_to(ui.PROJECT / "assets")).replace("/", "\\")


def difference_outside(first, second, rects, margin=6):
    """Return the differing pixels that fall outside the allowed hover rectangles."""
    left = Image.open(first).convert("RGB")
    right = Image.open(second).convert("RGB")
    assert left.size == right.size, (left.size, right.size)
    changed = ImageChops.difference(left, right).convert("L").point(lambda v: 255 if v > 8 else 0)
    allowed = Image.new("L", changed.size, 0)
    draw = ImageDraw.Draw(allowed)
    for rect in rects:
        draw.rectangle((rect[0] - margin, rect[1] - margin, rect[2] + margin, rect[3] + margin), fill=255)
    return ImageChops.subtract(changed, allowed).getbbox()


def setup():
    ui.OUT = ui.ROOT / "tests" / "out" / "gui_reference_picker"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets" / "Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    settings = ui.PROJECT / "settings"
    settings.mkdir(exist_ok=True)
    (settings / "project.json").write_text('{}', encoding="utf-8")
    source = ui.PROJECT / "assets" / "ZFestival.png"
    image = Image.new("RGBA", (48, 48), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    draw.ellipse((2, 2, 45, 45), fill=(222, 58, 20, 255))
    draw.ellipse((17, 6, 29, 29), fill=(255, 215, 86, 255))
    draw.ellipse((17, 19, 29, 42), fill=(255, 215, 86, 255))
    draw.ellipse((6, 17, 29, 29), fill=(255, 215, 86, 255))
    draw.ellipse((19, 17, 42, 29), fill=(255, 215, 86, 255))
    image.save(source)
    frames = {}
    for name, frame_uuid in [("Initial", ui.INITIAL_SPRITE_UUID), ("Preview", ui.SPRITE_UUID)]:
        frames[name] = {"uuid": frame_uuid, "rawTextureUuid": ui.TEXTURE_UUID,
            "width": 48, "height": 48, "rawWidth": 48, "rawHeight": 48,
            "trimX": 0, "trimY": 0, "rotated": False, "sprite": name}
    source.with_suffix(".png.meta").write_text(json.dumps({"uuid": ui.TEXTURE_UUID,
        "importer": "texture", "subMetas": frames}), encoding="utf-8")
    for i in range(90):
        folder = source.parent / "Gallery" / f"Module{i:02}"
        folder.mkdir(parents=True, exist_ok=True)
        png = folder / "1.png"
        texture_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, f"picker-texture-{i}"))
        frame_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, f"picker-frame-{i}"))
        Image.new("RGBA", (24, 16), ((i * 37) % 255, 150, (i * 71) % 255, 255)).save(png)
        png.with_suffix(".png.meta").write_text(json.dumps({"uuid": texture_uuid,
            "importer": "texture", "subMetas": {"1": {"uuid": frame_uuid,
            "rawTextureUuid": texture_uuid, "width": 24, "height": 16,
            "trimX": 0, "trimY": 0, "sprite": "1", "rotated": False}}}), encoding="utf-8")
    rotated_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-rotated"))
    rotated_texture_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-rotated-texture"))
    rotated = source.parent / "Rotated.png"
    atlas = Image.new("RGBA", (32, 32), (0, 0, 0, 0))
    draw = ImageDraw.Draw(atlas)
    draw.rectangle((4, 6, 9, 11), fill=(255, 0, 0, 255))
    draw.rectangle((4, 12, 9, 17), fill=(0, 255, 0, 255))
    atlas.save(rotated)
    rotated.with_suffix(".png.meta").write_text(json.dumps({"uuid": rotated_texture_uuid,
        "importer": "texture", "subMetas": {"Crop": {"uuid": rotated_uuid,
        "rawTextureUuid": rotated_texture_uuid, "width": 12, "height": 6,
        "trimX": 4, "trimY": 6, "sprite": "Crop", "rotated": True}}}), encoding="utf-8")
    broken_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-broken"))
    (source.parent / "Broken.png.meta").write_text(json.dumps({"uuid": str(uuid.uuid4()),
        "importer": "texture", "subMetas": {"Missing": {"uuid": broken_uuid,
        "width": 20, "height": 20, "trimX": 0, "trimY": 0}}}), encoding="utf-8")
    return source, rotated_uuid, broken_uuid


def unchanged(result, before, after):
    assert before == after and not result["dirty"]
    assert result["document"][12]["_spriteFrame"] == {"__uuid__": ui.INITIAL_SPRITE_UUID}


def color_at(image, rect, x_fraction, y_fraction):
    x = int(rect[0] + (rect[2] - rect[0]) * x_fraction)
    y = int(rect[1] + (rect[3] - rect[1]) * y_fraction)
    return image.getpixel((x, y))[:3]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/prefab_gui_imgui.exe")
    args = parser.parse_args()
    source, rotated_uuid, broken_uuid = setup()
    open_picker = [{"frame": 2, "op": "scroll", "y": 9000}] + ui.click(4, "12:/_spriteFrame")
    choose = open_picker + ui.click(100, "asset-choice:" + ui.SPRITE_UUID)
    # 打开窗口默认定位当前引用所在图集：ZFestival.png 只有 Initial / Preview 两帧。
    current_atlas = relative_source(source)
    for scale in [1, 1.5, 2]:
        name = f"picker_grid_{scale}"
        result, before, after = ui.run(args.exe, name, choose + ui.click(104, "reference-details"), scale=scale, frames=132)
        unchanged(result, before, after)
        assert result["picker"]["grid"] and result["picker"]["thumbnailSize"] == 96
        assert result["picker"]["atlas"] == current_atlas
        assert result["picker"]["current"] != result["picker"]["pending"]
        assert 0 < result["picker"]["cachedThumbnails"] < 94
        controls = result["controls"]
        tile, bounds = controls["asset-choice:" + ui.INITIAL_SPRITE_UUID], controls["reference-choices"]
        assert bounds[1] - 4 * scale <= tile[1] < tile[3] <= bounds[3] + 4 * scale
        assert controls["reference-current"][2] < controls["reference-pending"][0]
        assert controls["reference-log"][3] <= controls["reference-close"][1]
        assert controls["reference-clear"][2] < controls["reference-close"][0]
        image = Image.open(ui.OUT / (name + ".png"))
        preview = controls["reference-preview"]
        assert preview[2] - preview[0] > 48
        assert color_at(image, preview, 0.5, 0.2)[0] > 150
        corner = color_at(image, preview, 0.02, 0.02)
        assert max(corner) - min(corner) < 15, corner
        assert "asset-thumbnail:" + ui.SPRITE_UUID in controls

    one, _, _ = ui.run(args.exe, "picker_1x", choose + ui.click(104, "reference-zoom:1"), frames=122)
    four, _, _ = ui.run(args.exe, "picker_4x", choose + ui.click(104, "reference-zoom:3"), frames=122)
    assert one["controls"]["reference-preview"][2] - one["controls"]["reference-preview"][0] == 48
    assert four["controls"]["reference-preview"][2] - four["controls"]["reference-preview"][0] == 192
    listed, before, after = ui.run(args.exe, "picker_list", choose + ui.click(104, "reference-list"), frames=122)
    unchanged(listed, before, after)
    assert not listed["picker"]["grid"]
    resized, before, after = ui.run(args.exe, "picker_thumbnail_size", choose + ui.click(104, "reference-thumbnail-size"), frames=122)
    unchanged(resized, before, after)
    assert 64 <= resized["picker"]["thumbnailSize"] <= 160 and resized["picker"]["thumbnailSize"] != 96

    # 左侧图集列表：点击具体图集只显示该图集，点击「全部」显示所有 SpriteFrame。
    module = relative_source(ui.PROJECT / "assets" / "Gallery" / "Module00" / "1.png")
    picked, before, after = ui.run(args.exe, "picker_atlas_choice",
        open_picker + ui.click(100, atlas_key(module)), frames=125)
    unchanged(picked, before, after)
    assert picked["picker"]["atlas"] == module
    assert sum(k.startswith("asset-choice:") for k in picked["controls"]) == 1
    everything, before, after = ui.run(args.exe, "picker_atlas_all",
        open_picker + ui.click(100, "atlas-choice:all"), frames=125)
    unchanged(everything, before, after)
    assert everything["picker"]["atlas"] == ""
    assert sum(k.startswith("asset-choice:") for k in everything["controls"]) > 2
    # 当前引用不在资源库里时定位不到图集，退回「全部」。
    unknown_uuid = str(uuid.uuid4())
    unknown_data = ui.fixture()
    unknown_data[12]["_spriteFrame"] = {"__uuid__": unknown_uuid}
    unknown, before, after = ui.run(args.exe, "picker_atlas_unknown", open_picker, frames=125, data=unknown_data)
    assert before == after and not unknown["dirty"]
    assert unknown["document"][12]["_spriteFrame"] == {"__uuid__": unknown_uuid}
    assert unknown["picker"]["atlas"] == ""
    assert sum(k.startswith("asset-choice:") for k in unknown["controls"]) > 2

    search = choose + ui.text_edit(104, "reference-search", ui.SPRITE_UUID, enter=False)
    searched, before, after = ui.run(args.exe, "picker_search_uuid", search, frames=125)
    unchanged(searched, before, after)
    assert searched["picker"]["atlas"] == current_atlas
    assert sum(k.startswith("asset-choice:") for k in searched["controls"]) == 1
    by_path, before, after = ui.run(args.exe, "picker_search_path", open_picker +
        ui.click(100, "atlas-choice:all") + ui.text_edit(104, "reference-search", "Gallery/Module57", enter=False), frames=128)
    unchanged(by_path, before, after)
    assert sum(k.startswith("asset-choice:") for k in by_path["controls"]) == 1
    cleared, before, after = ui.run(args.exe, "picker_search_clear", search + ui.click(116, "reference-search-clear"), frames=128)
    unchanged(cleared, before, after)
    assert cleared["picker"]["search"] == "" and cleared["picker"]["pending"] == {"__uuid__": ui.SPRITE_UUID}
    copied, before, after = ui.run(args.exe, "picker_copy", choose + ui.click(104, "reference-details") +
        ui.click(112, "reference-copy"), frames=128)
    unchanged(copied, before, after)
    assert copied["clipboard"] == str(source).replace("/", "\\") + "\n" + ui.SPRITE_UUID
    escaped, before, after = ui.run(args.exe, "picker_escape", choose + key(108, "escape"), frames=120)
    unchanged(escaped, before, after)
    assert not escaped["picker"]["open"]
    entered, before, after = ui.run(args.exe, "picker_enter", choose + key(108, "enter"), frames=120)
    assert entered["dirty"] and before == after and not entered["picker"]["open"]
    assert entered["document"][12]["_spriteFrame"] == {"__uuid__": ui.SPRITE_UUID}
    search_entered, _, _ = ui.run(args.exe, "picker_search_enter", search + key(116, "down") + key(120, "enter"), frames=130)
    assert search_entered["dirty"] and not search_entered["picker"]["open"]
    doubled, _, _ = ui.run(args.exe, "picker_double", choose + ui.click(102, "asset-choice:" + ui.SPRITE_UUID), frames=120)
    assert doubled["dirty"] and not doubled["picker"]["open"]
    navigated, before, after = ui.run(args.exe, "picker_keyboard", choose + key(108, "left"), frames=120)
    unchanged(navigated, before, after)
    assert navigated["picker"]["pending"] != {"__uuid__": ui.SPRITE_UUID}
    emptied, before, after = ui.run(args.exe, "picker_clear_cancel", choose + ui.click(104, "reference-clear") + key(108, "escape"), frames=120)
    unchanged(emptied, before, after)
    for frame_uuid, word, name in [(rotated_uuid, "Rotated", "picker_rotated"), (broken_uuid, "Broken", "picker_missing")]:
        actions = open_picker + ui.click(100, "atlas-choice:all") + \
            ui.text_edit(104, "reference-search", word, enter=False) + ui.click(116, "asset-choice:" + frame_uuid)
        result, before, after = ui.run(args.exe, name, actions, frames=142)
        unchanged(result, before, after)
        if name == "picker_rotated":
            assert result["pickerPreview"]["width"] == 12 and result["pickerPreview"]["height"] == 6
            image = Image.open(ui.OUT / (name + ".png"))
            rect = result["controls"]["reference-preview"]
            assert color_at(image, rect, 0.25, 0.5) == (255, 0, 0)
            assert color_at(image, rect, 0.75, 0.5) == (0, 255, 0)
        else:
            assert result["pickerPreview"]["error"] and "reference-preview" not in result["controls"]

    # 缩略图悬停只高亮自身，不再弹出 TIP：两张图的差异必须落在两个被悬停的矩形内。
    tipped, before, after = ui.run(args.exe, "picker_hover_thumbnail",
        choose + hover("asset-choice:" + ui.SPRITE_UUID, 106, 158), frames=160)
    unchanged(tipped, before, after)
    other, before, after = ui.run(args.exe, "picker_hover_atlas",
        choose + hover("atlas-choice:all", 106, 158), frames=160)
    unchanged(other, before, after)
    shots = [Image.open(ui.OUT / "picker_hover_thumbnail.png").convert("RGB"),
             Image.open(ui.OUT / "picker_hover_atlas.png").convert("RGB")]
    assert ImageChops.difference(*shots).getbbox() is not None, "两次悬停应各自高亮自己的控件"
    outside = difference_outside(ui.OUT / "picker_hover_thumbnail.png", ui.OUT / "picker_hover_atlas.png",
        [tipped["controls"]["asset-choice:" + ui.SPRITE_UUID], other["controls"]["atlas-choice:all"]])
    assert outside is None, outside
    print("All reference picker scenarios passed:", ui.OUT)


if __name__ == "__main__":
    main()
