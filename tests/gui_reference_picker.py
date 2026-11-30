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


def difference_outside(first, second, rects, margin=6, bounds=None):
    """Return the differing pixels that fall outside the allowed hover rectangles."""
    left = Image.open(first).convert("RGB")
    right = Image.open(second).convert("RGB")
    assert left.size == right.size, (left.size, right.size)
    changed = ImageChops.difference(left, right).convert("L").point(lambda v: 255 if v > 8 else 0)
    allowed = Image.new("L", changed.size, 255 if bounds else 0)
    draw = ImageDraw.Draw(allowed)
    if bounds:
        draw.rectangle(bounds, fill=0)
    for rect in rects:
        draw.rectangle((rect[0] - margin, rect[1] - margin, rect[2] + margin, rect[3] + margin), fill=255)
    return ImageChops.subtract(changed, allowed).getbbox()


def setup(output=None):
    ui.OUT = output or ui.ROOT / "tests" / "out" / "gui_reference_picker"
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
    # 嵌套图集：验证打开窗口时自动展开当前引用所在图集的所有父目录。
    nested_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-nested"))
    nested_texture_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-nested-texture"))
    nested = source.parent / "Gallery" / "Deep" / "Nested.png"
    nested.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", (16, 16), (10, 200, 120, 255)).save(nested)
    nested.with_suffix(".png.meta").write_text(json.dumps({"uuid": nested_texture_uuid,
        "importer": "texture", "subMetas": {"Frame": {"uuid": nested_uuid,
        "rawTextureUuid": nested_texture_uuid, "width": 16, "height": 16,
        "trimX": 0, "trimY": 0, "sprite": "Frame", "rotated": False}}}), encoding="utf-8")
    return source, rotated_uuid, broken_uuid, nested_uuid


def unchanged(result, before, after):
    assert before == after and not result["dirty"]
    assert result["document"][12]["_spriteFrame"] == {"__uuid__": ui.INITIAL_SPRITE_UUID}


def color_at(image, rect, x_fraction, y_fraction):
    x = int(rect[0] + (rect[2] - rect[0]) * x_fraction)
    y = int(rect[1] + (rect[3] - rect[1]) * y_fraction)
    return image.getpixel((x, y))[:3]


def rclick(frame, target):
    return [{"frame": frame, "op": "click", "target": target, "button": 1},
            {"frame": frame + 1, "op": "release", "target": target, "button": 1}]


def copy_layout(result):
    controls = result["controls"]
    for kind in ["current", "pending"]:
        field = controls["reference-" + kind]
        button = controls["reference-copy-" + kind + "-name"]
        folder = controls["reference-open-" + kind + "-dir"]
        assert field[2] < button[0], (field, button)
        assert abs(field[1] - button[1]) < 1 and abs(field[3] - button[3]) < 1, (field, button)
        assert abs((button[2] - button[0]) - (button[3] - button[1])) < 1, button
        # 打开目录按钮紧贴复制按钮右侧，同高同宽。
        assert button[2] < folder[0], (button, folder)
        assert abs(folder[1] - button[1]) < 1 and abs(folder[3] - button[3]) < 1, (folder, button)
        assert abs((folder[2] - folder[0]) - (folder[3] - folder[1])) < 1, folder
    assert controls["reference-open-current-dir"][2] < controls["reference-pending"][0]
    # 搜索行：历史下拉在最左、清除按钮在最右；标签行的图标列不应超出搜索行右缘。
    search, clear, history = (controls["reference-search"], controls["reference-search-clear"],
                              controls["reference-search-history"])
    assert abs(search[1] - clear[1]) < 1 and abs(search[1] - history[1]) < 1, (search, clear, history)
    assert history[2] < search[0] and search[2] < clear[0], (history, search, clear)
    assert controls["reference-open-pending-dir"][2] <= clear[2] + 1
    window = controls["reference-window"]
    assert controls["reference-open-pending-dir"][2] <= window[2]
    # 交给资源管理器的是规范化反斜杠路径；资源来源路径本身混用正斜杠，直接用会退到「此电脑」。
    expected = str(ui.PROJECT / "assets" / "ZFestival.png")
    for kind in ["current", "pending"]:
        reveal = result["picker"]["reveal" + kind.capitalize()]
        assert reveal == expected, (kind, reveal, expected)
        assert "\\" in reveal and "/" not in reveal, reveal


def copy_names(exe, open_picker, choose, unknown_data):
    # 两个图标分别对应原引用和暂选引用；复制不会关闭弹窗或提交暂选。
    for kind, expected in [("current", "Initial"), ("pending", "Preview")]:
        result, before, after = ui.run(exe, "picker_copy_" + kind,
            choose + ui.click(104, "reference-copy-" + kind + "-name"), frames=128)
        unchanged(result, before, after)
        assert result["clipboard"] == expected and result["picker"]["open"]
        assert result["picker"]["pending"] == {"__uuid__": ui.SPRITE_UUID}
        assert result["picker"]["copyTip"] == "已成功复制：" + expected
        assert "copy-success-tip" in result["controls"]

    # 用真实经过时间验证：移开鼠标仍显示、到期消失、连续复制重新计时。
    # Leave headroom for rendering the larger dialog before the two-second expiry.
    for milliseconds, visible in [(1000, True), (2100, False)]:
        result, before, after = ui.run(exe, f"picker_copy_tip_{milliseconds}", choose +
            ui.click(104, "reference-copy-current-name") + [{"frame": 108, "op": "wait", "ms": milliseconds}] +
            hover("reference-search", 110, 112), frames=114)
        unchanged(result, before, after)
        assert result["clipboard"] == "Initial" and result["picker"]["open"]
        assert result["picker"]["copyTip"] == ("已成功复制：Initial" if visible else "")
        assert ("copy-success-tip" in result["controls"]) == visible
    refreshed, before, after = ui.run(exe, "picker_copy_tip_refresh", choose +
        ui.click(104, "reference-copy-current-name") + [{"frame": 108, "op": "wait", "ms": 1000}] +
        ui.click(112, "reference-copy-pending-name") + [{"frame": 116, "op": "wait", "ms": 1000}], frames=122)
    unchanged(refreshed, before, after)
    assert refreshed["clipboard"] == "Preview" and refreshed["picker"]["copyTip"] == "已成功复制：Preview"
    assert "copy-success-tip" in refreshed["controls"]

    source = ui.PROJECT / "assets" / "CopyNames.png"
    Image.new("RGBA", (16, 16), (30, 180, 240, 255)).save(source)
    names = [("目录/中文按钮.png", "中文按钮"), ("目录\\音效.版本.PNG", "音效.版本"),
             ("图标.png.backup", "图标.png.backup"), ("超长图片" + "图" * 360 + ".png", "超长图片" + "图" * 360)]
    frames = {}
    for i, (name, _) in enumerate(names):
        frame_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, f"picker-copy-name-{i}"))
        frames[name] = {"uuid": frame_uuid, "width": 16, "height": 16, "trimX": 0, "trimY": 0, "sprite": name}
    source.with_suffix(".png.meta").write_text(json.dumps({"uuid": str(uuid.uuid4()), "importer": "texture",
        "subMetas": frames}, ensure_ascii=False), encoding="utf-8")
    for i, (name, expected) in enumerate(names):
        frame_uuid = frames[name]["uuid"]
        data = ui.fixture()
        data[12]["_spriteFrame"] = {"__uuid__": frame_uuid}
        for kind in ["current", "pending"]:
            result, before, after = ui.run(exe, f"picker_copy_name_{i}_{kind}",
                open_picker + ui.click(104, "reference-copy-" + kind + "-name"), frames=132, data=data)
            assert before == after and not result["dirty"] and result["document"] == data
            assert result["clipboard"] == expected and result["picker"]["open"]
            assert result["picker"]["copyTip"] == "已成功复制：" + expected

    # 先复制有效帧，再点击禁用图标，剪贴板必须保留有效帧名。
    cleared, before, after = ui.run(exe, "picker_copy_cleared", choose +
        ui.click(104, "reference-copy-current-name") + ui.click(108, "reference-clear") +
        ui.click(112, "reference-copy-pending-name"), frames=132)
    unchanged(cleared, before, after)
    assert cleared["clipboard"] == "Initial" and cleared["picker"]["pending"] is None and cleared["picker"]["open"]
    for kind, data in [("unknown", unknown_data), ("none", ui.fixture())]:
        if kind == "none":
            data[12]["_spriteFrame"] = None
        actions = open_picker + ui.click(100, "atlas-choice:all") + \
            ui.text_edit(104, "reference-search", ui.SPRITE_UUID, enter=False) + \
            ui.click(116, "asset-choice:" + ui.SPRITE_UUID) + ui.click(120, "reference-copy-pending-name") + \
            ui.click(124, "reference-copy-current-name")
        if kind == "none":
            actions += ui.click(128, "reference-clear") + ui.click(132, "reference-copy-pending-name")
        result, before, after = ui.run(exe, "picker_copy_" + kind, actions, frames=154, data=data)
        assert before == after and not result["dirty"] and result["document"] == data
        assert result["clipboard"] == "Preview" and result["picker"]["open"]


def open_dir_menu(exe, choose):
    # 右键缩略图应弹出「打开切图所在目录」菜单项。只验证弹出，不点击（避免拉起资源管理器）。
    result, before, after = ui.run(exe, "picker_context_open_dir",
        choose + rclick(104, "asset-choice:" + ui.INITIAL_SPRITE_UUID), frames=120)
    unchanged(result, before, after)
    assert result["picker"]["open"]
    assert "asset-open-dir:" + ui.INITIAL_SPRITE_UUID in result["controls"], sorted(result["controls"])


def readonly_property(exe):
    """The inspector SpriteFrame value is selectable/copyable but cannot be edited."""
    frame_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-readonly-property"))
    source = ui.PROJECT / "assets" / "PublicButton1" / "UIAtlas2.png"
    source.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", (20, 20), (40, 150, 220, 255)).save(source)
    frame_name = "PublicButton1\\UIAtlas2_Public_PublicButton_PublicButton1_btn_return_main.png"
    texture_uuid = str(uuid.uuid4())
    source.with_suffix(".png.meta").write_text(json.dumps({"uuid": texture_uuid, "importer": "texture",
        "subMetas": {frame_name: {"uuid": frame_uuid, "rawTextureUuid": texture_uuid,
        "width": 20, "height": 20, "rawWidth": 20, "rawHeight": 20,
        "trimX": 0, "trimY": 0, "sprite": frame_name, "rotated": False}}}), encoding="utf-8")
    data = ui.fixture()
    data[12]["_spriteFrame"] = {"__uuid__": frame_uuid}
    expected = "UIAtlas2_Public_PublicButton_PublicButton1_btn_return_main"
    field = "12:/_spriteFrame"
    visible = [{"frame": 2, "op": "scroll", "y": 9000}]

    layout, before, after = ui.run(exe, "sprite_frame_readonly_layout", visible, data=data, frames=140)
    assert before == after and not layout["dirty"]
    assert layout["propertyLabels"][field + ":value"] == expected
    assert field in layout["controls"] and field + ":choose" in layout["controls"]

    copied, before, after = ui.run(exe, "sprite_frame_readonly_copy",
        visible + ui.copy_text(24, field), data=data, frames=40)
    assert before == after and not copied["dirty"]
    assert copied["clipboard"] == expected
    assert copied["document"][12]["_spriteFrame"] == {"__uuid__": frame_uuid}

    edited, before, after = ui.run(exe, "sprite_frame_readonly_edit",
        visible + ui.text_edit(24, field, "Changed", enter=True), data=data, frames=44)
    assert before == after and not edited["dirty"]
    assert edited["document"][12]["_spriteFrame"] == {"__uuid__": frame_uuid}

    picker, before, after = ui.run(exe, "sprite_frame_readonly_picker",
        visible + ui.click(24, field + ":choose"), data=data, frames=140)
    assert before == after and not picker["dirty"]
    assert picker["picker"]["open"]


def source_sprite_map(exe, client_mui=False):
    """隔离验证 assets 内图集，以及 VK 从 client/mui 读取的图集。"""
    saved = (ui.OUT, ui.PROJECT, ui.PREFABS)
    ui.OUT = saved[0] / "isolated_source_names"
    if client_mui:
        ui.OUT = saved[0] / "isolated_source_names_vk"
        ui.PROJECT = ui.OUT / "tools" / "CocosCreator" / "project"
        atlas_root = ui.OUT / "client" / "mui" / "UIAtlas2"
        atlas_path = Path("Activity/Match_3/Match_3.plist")
        slice_name = "imgTitle.png"
    else:
        ui.PROJECT = ui.OUT / "project"
        atlas_root = ui.PROJECT / "assets" / "UIAtlas2"
        atlas_path = Path("Public/PublicButton/PublicButton1.png")
        slice_name = "Btn_FuncTion.png"
    ui.PREFABS = ui.PROJECT / "assets" / "Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    (ui.PROJECT / "settings").mkdir(parents=True, exist_ok=True)
    (ui.PROJECT / "settings" / "project.json").write_text("{}", encoding="utf-8")
    try:
        frame_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-source-sprite"))
        atlas = atlas_root / atlas_path
        atlas.parent.mkdir(parents=True, exist_ok=True)
        frame_name = "_".join(("UIAtlas2", *atlas_path.with_suffix("").parts, slice_name))
        atlas.with_suffix(atlas.suffix + ".meta").write_text(json.dumps({
            "uuid": str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-source-atlas")),
            "importer": "asset" if client_mui else "texture",
            "subMetas": {frame_name: {"uuid": frame_uuid, "importer": "sprite-frame", "width": 16, "height": 16,
                "trimX": 0, "trimY": 0, "rotated": False}}}, ensure_ascii=False),
            encoding="utf-8")
        sprite = ui.PROJECT / "UIAtlas2" / atlas_path.with_suffix("") / slice_name
        sprite.parent.mkdir(parents=True, exist_ok=True)
        Image.new("RGBA", (16, 16), (10, 200, 90, 255)).save(sprite)
        Image.new("RGBA", (16, 16), (10, 200, 90, 255)).save(atlas.with_suffix(".png"))
        if client_mui:
            atlas.write_text('<?xml version="1.0"?><plist version="1.0"><dict/></plist>', encoding="utf-8")

        data = ui.fixture()
        data[12]["_spriteFrame"] = {"__uuid__": frame_uuid}
        open_picker = [{"frame": 2, "op": "scroll", "y": 9000}] + ui.click(4, "12:/_spriteFrame:choose")
        result, before, after = ui.run(exe, "picker_source_sprite",
            open_picker + rclick(104, "asset-choice:" + frame_uuid), frames=126, data=data)
        # 不套 unchanged()：这里故意把当前引用换成图集帧。
        assert before == after and not result["dirty"]
        assert "asset-open-dir:" + frame_uuid in result["controls"], sorted(result["controls"])
        for key in ("revealCurrent", "revealPending"):
            reveal = result["picker"][key]
            assert reveal == str(sprite), (key, reveal, str(sprite))
        assert result["propertyLabels"]["asset-slice-name:" + frame_uuid] == slice_name
        assert result["propertyLabels"]["asset-frame-name:" + frame_uuid] == frame_name

        # 切图被改名/删除时退回打开它所在的目录，而不是图集文件。
        sprite.unlink()
        result, before, after = ui.run(exe, "picker_source_sprite_gone", open_picker, frames=126, data=data)
        assert before == after and not result["dirty"]
        assert result["picker"]["revealCurrent"] == str(sprite.parent), result["picker"]["revealCurrent"]
        assert result["propertyLabels"]["asset-slice-name:" + frame_uuid] == slice_name

        # 源目录也不存在时，不应打开打包后的图集目录。
        sprite.parent.rmdir()
        listed, before, after = ui.run(exe, "picker_source_sprite_list",
            open_picker + ui.click(104, "reference-list"), frames=126, data=data)
        assert before == after and not listed["dirty"]
        assert not listed["picker"]["revealCurrent"] and not listed["picker"]["revealPending"], listed["picker"]
        assert listed["propertyLabels"]["asset-slice-name:" + frame_uuid] == slice_name
        assert listed["propertyLabels"]["asset-frame-name:" + frame_uuid] == frame_name
    finally:
        ui.OUT, ui.PROJECT, ui.PREFABS = saved


def automatic_zoom(exe, open_picker):
    # Keep all zoom fixtures visible; the main catalog intentionally contains 90+ frames.
    saved = (ui.OUT, ui.PROJECT, ui.PREFABS)
    ui.OUT = saved[0] / "isolated_zoom"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets" / "Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    (ui.PROJECT / "settings").mkdir(exist_ok=True)
    (ui.PROJECT / "settings" / "project.json").write_text("{}", encoding="utf-8")
    try:
        for name in ("ZFestival.png", "ZFestival.png.meta"):
            (ui.PROJECT / "assets" / name).write_bytes((saved[1] / "assets" / name).read_bytes())
        automatic_zoom_cases(exe, open_picker)
    finally:
        ui.OUT, ui.PROJECT, ui.PREFABS = saved


def automatic_zoom_cases(exe, open_picker):
    ids = {}
    def add_image(name, size):
        ids[name] = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-auto-" + name))
        texture_uuid = str(uuid.uuid5(uuid.NAMESPACE_URL, "picker-auto-texture-" + name))
        source = ui.PROJECT / "assets" / ("Auto" + name + ".png")
        Image.new("RGBA", size, (30, 180, 90, 255)).save(source)
        source.with_suffix(".png.meta").write_text(json.dumps({"uuid": texture_uuid,
            "importer": "texture", "subMetas": {name: {"uuid": ids[name],
            "rawTextureUuid": texture_uuid, "width": size[0], "height": size[1],
            "trimX": 0, "trimY": 0, "sprite": name, "rotated": False}}}), encoding="utf-8")
    # These must exceed the preview even when the dialog fills a large monitor.
    for name, size in [("Wide", (8192, 32)), ("Tall", (32, 8192)), ("Medium", (300, 300))]:
        add_image(name, size)
    all_frames = open_picker + ui.click(100, "atlas-choice:all")
    for name in ("Wide", "Tall"):
        result, before, after = ui.run(exe, "picker_auto_" + name,
            all_frames + ui.click(104, "asset-choice:" + ids[name]), frames=140)
        unchanged(result, before, after)
        assert result["picker"]["previewMode"] == 0
        rect, viewport = (result["controls"][key] for key in ("reference-preview", "reference-preview-viewport"))
        assert viewport[0] - 1 <= rect[0] < rect[2] <= viewport[2] + 1
        assert viewport[1] - 1 <= rect[1] < rect[3] <= viewport[3] + 1
    # Exactly filling the preview remains 1x; one pixel too wide switches to fit.
    exact = (int(viewport[2] - viewport[0]), int(viewport[3] - viewport[1]))
    for name, size, mode in [("Exact", exact, 1), ("Over", (exact[0] + 1, exact[1]), 0)]:
        add_image(name, size)
        result, _, _ = ui.run(exe, "picker_auto_" + name,
            all_frames + ui.click(104, "asset-choice:" + ids[name]), frames=140)
        assert result["picker"]["previewMode"] == mode
    manual = all_frames + ui.click(104, "asset-choice:" + ids["Wide"]) + ui.click(120, "reference-zoom:3")
    result, _, _ = ui.run(exe, "picker_auto_manual", manual, frames=140)
    assert result["picker"]["previewMode"] == 3
    switched = manual + ui.click(128, "asset-choice:" + ui.INITIAL_SPRITE_UUID)
    result, _, _ = ui.run(exe, "picker_auto_switch_small", switched, frames=152)
    assert result["picker"]["previewMode"] == 1
    rect = result["controls"]["reference-preview"]
    assert rect[2] - rect[0] == rect[3] - rect[1] == 48
    same = switched + ui.click(136, "reference-zoom:2") + ui.click(144, "asset-choice:" + ui.INITIAL_SPRITE_UUID)
    result, _, _ = ui.run(exe, "picker_auto_same_selection", same, frames=164)
    assert result["picker"]["previewMode"] == 2
    result, _, _ = ui.run(exe, "picker_auto_reopen", manual + key(128, "escape") +
        ui.click(136, "12:/_spriteFrame:choose"), frames=170)
    assert result["picker"]["previewMode"] == 1
    medium = all_frames + ui.click(104, "asset-choice:" + ids["Medium"])
    resize = [{"frame": 122, "op": "window-size", "name": "选择引用 · SpriteFrame", "width": 680, "height": 480}]
    small, _, _ = ui.run(exe, "picker_auto_resize_small", medium + resize, frames=150)
    assert small["picker"]["previewMode"] == 0
    large, _, _ = ui.run(exe, "picker_auto_resize_large", medium + resize + [
        {"frame": 138, "op": "window-size", "name": "选择引用 · SpriteFrame", "width": 1600, "height": 900}], frames=170)
    assert large["picker"]["previewMode"] == 1
    fixed, _, _ = ui.run(exe, "picker_auto_resize_manual", medium + ui.click(116, "reference-zoom:2") + resize, frames=150)
    assert fixed["picker"]["previewMode"] == 2


def window_follow(exe, choose):
    title = "选择引用 · SpriteFrame"
    def checkpoint(frame, label):
        return {"frame": frame, "op": "reference-checkpoint", "label": label}
    for scale in (1, 1.5, 2):
        actions = [{"frame": 1, "op": "viewport-size", "width": 1800 * scale, "height": 1000 * scale}] + choose + [
            checkpoint(106, "opened"),
            {"frame": 108, "op": "window-size", "name": title, "width": 1000 * scale, "height": 700 * scale},
            {"frame": 109, "op": "window-position", "name": title, "x": 80 * scale, "y": 60 * scale},
            checkpoint(114, "manual"), checkpoint(118, "manual_preserved"),
            {"frame": 120, "op": "viewport-size", "width": 1900 * scale, "height": 1100 * scale},
            checkpoint(128, "grown"),
            {"frame": 130, "op": "viewport-size", "width": 1200 * scale, "height": 800 * scale},
            checkpoint(138, "shrunk"),
            {"frame": 140, "op": "maximize-window"}, checkpoint(152, "maximized"),
            {"frame": 154, "op": "restore-window"}, checkpoint(166, "restored"),
        ]
        actions += ui.click(168, "reference-close") + [{"frame": 172, "op": "scroll", "y": 9000}]
        actions += ui.click(176, "12:/_spriteFrame:choose")
        actions += [checkpoint(186, "reopened")]
        result, before, after = ui.run(exe, f"picker_window_follow_{scale}", actions, scale=scale, frames=190)
        unchanged(result, before, after)
        samples = {e["label"]: e for e in result["events"] if e["op"] == "reference-checkpoint"}
        for label, sample in samples.items():
            controls = sample["controls"]
            bounds = controls["reference-window"]
            if label.startswith("manual"):
                expected = [80 * scale, 60 * scale, 1080 * scale, 760 * scale]
            else:
                work, margin = sample["workBounds"], 32 * scale
                expected = [work[0] + margin, work[1] + margin, work[2] - margin, work[3] - margin]
            assert all(abs(a - b) <= 1 for a, b in zip(bounds, expected)), (scale, label, bounds, expected)
            for key in ("reference-current", "reference-pending", "reference-search", "reference-choices",
                        "reference-clear", "reference-confirm", "reference-close"):
                rect = controls[key]
                assert bounds[0] <= rect[0] < rect[2] <= bounds[2], (label, key, rect, bounds)
                assert bounds[1] <= rect[1] < rect[3] <= bounds[3], (label, key, rect, bounds)
            assert sample["picker"]["current"] == {"__uuid__": ui.INITIAL_SPRITE_UUID}
            expected_pending = ui.INITIAL_SPRITE_UUID if label == "reopened" else ui.SPRITE_UUID
            assert sample["picker"]["pending"] == {"__uuid__": expected_pending}
        assert samples["maximized"]["maximized"] and not samples["restored"]["maximized"]
        assert samples["shrunk"]["workBounds"] == samples["restored"]["workBounds"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--window-only", action="store_true")
    args = parser.parse_args()
    source, rotated_uuid, broken_uuid, nested_uuid = setup()
    open_picker = [{"frame": 2, "op": "scroll", "y": 9000}] + ui.click(4, "12:/_spriteFrame:choose")
    choose = open_picker + ui.click(100, "asset-choice:" + ui.SPRITE_UUID)
    window_follow(args.exe, choose)
    if args.window_only:
        return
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
        copy_layout(result)
        tile, bounds = controls["asset-choice:" + ui.INITIAL_SPRITE_UUID], controls["reference-choices"]
        assert bounds[1] - 4 * scale <= tile[1] < tile[3] <= bounds[3] + 4 * scale
        assert controls["reference-current"][2] < controls["reference-pending"][0]
        assert controls["reference-log"][3] <= controls["reference-close"][1]
        assert controls["reference-clear"][2] < controls["reference-close"][0]
        image = Image.open(ui.OUT / (name + ".png"))
        preview = controls["reference-preview"]
        assert result["picker"]["previewMode"] == 1
        assert preview[2] - preview[0] == preview[3] - preview[1] == 48
        window = controls["reference-window"]
        assert abs(window[0] + window[2] - image.width) <= 2, window
        assert abs(window[1] + window[3] - image.height) <= 2, window
        expected = [32 * scale, 32 * scale, image.width - 32 * scale, image.height - 32 * scale]
        assert all(abs(a - b) <= 1 for a, b in zip(window, expected)), (window, expected)
        assert result["propertyLabels"]["asset-slice-name:" + ui.SPRITE_UUID] == "Preview"
        assert result["propertyLabels"]["asset-frame-name:" + ui.SPRITE_UUID] == "Preview"
        assert color_at(image, preview, 0.5, 0.2)[0] > 150
        corner = color_at(image, preview, 0.02, 0.02)
        assert max(corner) - min(corner) < 15, corner
        assert "asset-thumbnail:" + ui.SPRITE_UUID in controls
        thumbnail = controls["asset-thumbnail:" + ui.SPRITE_UUID]
        assert thumbnail[2] - thumbnail[0] == thumbnail[3] - thumbnail[1] == 48

        minimum, before, after = ui.run(args.exe, f"picker_copy_minimum_{scale}", choose +
            [{"frame": 108, "op": "window-size", "name": "选择引用 · SpriteFrame", "width": 680 * scale, "height": 480 * scale}] +
            ui.click(112, "reference-copy-current-name"), scale=scale, frames=132)
        unchanged(minimum, before, after)
        copy_layout(minimum)
        window = minimum["controls"]["reference-window"]
        assert abs(window[2] - window[0] - 680 * scale) < 1, window
        assert minimum["clipboard"] == "Initial" and minimum["picker"]["open"]
        assert minimum["picker"]["pending"] == {"__uuid__": ui.SPRITE_UUID}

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

    # 左侧是可展开的文件树：目录节点递归筛选、叶子图集精确筛选，「全部」置顶。
    module = relative_source(ui.PROJECT / "assets" / "Gallery" / "Module00" / "1.png")
    module57 = relative_source(ui.PROJECT / "assets" / "Gallery" / "Module57" / "1.png")
    module_dir, deep_dir = "Gallery\\Module00", "Gallery\\Deep"
    nested_source = "Gallery\\Deep\\Nested.png"
    def module_frame(i):
        return str(uuid.uuid5(uuid.NAMESPACE_URL, f"picker-frame-{i}"))
    def thumbs(result):
        return sum(k.startswith("asset-choice:") for k in result["controls"])

    # 打开窗口默认定位当前图集（根目录叶子），不展开任何目录。
    default_tree, before, after = ui.run(args.exe, "picker_tree_default",
        open_picker + ui.click(104, "reference-details"), frames=130)
    unchanged(default_tree, before, after)
    assert default_tree["picker"]["atlas"] == current_atlas
    assert default_tree["picker"]["expanded"] == []
    assert "atlas-choice:" + current_atlas in default_tree["controls"]
    assert "atlas-choice:" + module not in default_tree["controls"]

    # 展开箭头只改展开状态：展开后子目录可见，再收起又隐藏。
    expanded, before, after = ui.run(args.exe, "picker_tree_expand",
        open_picker + ui.click(100, "atlas-toggle:Gallery") + ui.click(104, "atlas-toggle:" + module_dir), frames=132)
    unchanged(expanded, before, after)
    assert "Gallery" in expanded["picker"]["expanded"] and module_dir in expanded["picker"]["expanded"]
    assert "atlas-choice:" + module_dir in expanded["controls"] and "atlas-choice:" + module in expanded["controls"]
    collapsed, before, after = ui.run(args.exe, "picker_tree_collapse",
        open_picker + ui.click(100, "atlas-toggle:Gallery") + ui.click(104, "atlas-toggle:" + module_dir) +
        ui.click(108, "atlas-toggle:Gallery"), frames=136)
    unchanged(collapsed, before, after)
    assert "Gallery" not in collapsed["picker"]["expanded"]
    assert "atlas-choice:Gallery" in collapsed["controls"]
    assert "atlas-choice:" + module_dir not in collapsed["controls"]

    # 点击目录节点：递归筛选该目录自身及所有子路径，叶子图集节点只筛选该图集。
    recursive, before, after = ui.run(args.exe, "picker_tree_dir_filter",
        open_picker + ui.click(100, "atlas-toggle:Gallery") + ui.click(104, "atlas-choice:Gallery"), frames=132)
    unchanged(recursive, before, after)
    assert recursive["picker"]["atlas"] == "Gallery"
    assert recursive["picker"]["expanded"] == ["Gallery"]
    assert thumbs(recursive) > 2 and "asset-choice:" + module_frame(0) in recursive["controls"]
    assert "asset-choice:" + ui.SPRITE_UUID not in recursive["controls"]
    picked, before, after = ui.run(args.exe, "picker_atlas_choice",
        open_picker + ui.click(100, "atlas-toggle:Gallery") + ui.click(104, "atlas-toggle:" + module_dir) +
        ui.click(108, atlas_key(module)), frames=138)
    unchanged(picked, before, after)
    assert picked["picker"]["atlas"] == module
    assert thumbs(picked) == 1

    # 当前引用在嵌套目录里：打开窗口自动展开全部父目录并选中该图集。
    nested_data = ui.fixture()
    nested_data[12]["_spriteFrame"] = {"__uuid__": nested_uuid}
    located, before, after = ui.run(args.exe, "picker_tree_locate", open_picker, frames=130, data=nested_data)
    assert before == after and not located["dirty"]
    assert located["document"][12]["_spriteFrame"] == {"__uuid__": nested_uuid}
    assert located["picker"]["atlas"] == nested_source
    assert "Gallery" in located["picker"]["expanded"] and deep_dir in located["picker"]["expanded"]
    assert module_dir not in located["picker"]["expanded"]
    assert "atlas-choice:" + nested_source in located["controls"]

    # 当前引用排在很靠下的位置：打开窗口时图集树自动滚到该节点，不用手动往下找。
    # 依赖位于首屏之外的图集；图集数少于可视行数时该断言会失去意义。
    scrolled_data = ui.fixture()
    scrolled_data[12]["_spriteFrame"] = {"__uuid__": module_frame(89)}
    module89 = relative_source(ui.PROJECT / "assets" / "Gallery" / "Module89" / "1.png")
    scrolled, before, after = ui.run(args.exe, "picker_tree_scroll_locate", open_picker, frames=130, data=scrolled_data)
    assert before == after and not scrolled["dirty"]
    assert scrolled["picker"]["atlas"] == module89
    assert "atlas-choice:" + module89 in scrolled["controls"]
    assert scrolled["picker"]["atlasScrollY"] > 0

    everything, before, after = ui.run(args.exe, "picker_atlas_all",
        open_picker + ui.click(100, "atlas-choice:all"), frames=125)
    unchanged(everything, before, after)
    assert everything["picker"]["atlas"] == ""
    assert everything["picker"]["expanded"] == []
    assert thumbs(everything) > 2
    # 当前引用不在资源库里时定位不到图集，退回「全部」。
    unknown_uuid = str(uuid.uuid4())
    unknown_data = ui.fixture()
    unknown_data[12]["_spriteFrame"] = {"__uuid__": unknown_uuid}
    unknown, before, after = ui.run(args.exe, "picker_atlas_unknown", open_picker, frames=125, data=unknown_data)
    assert before == after and not unknown["dirty"]
    assert unknown["document"][12]["_spriteFrame"] == {"__uuid__": unknown_uuid}
    assert unknown["picker"]["atlas"] == ""
    assert unknown["picker"]["expanded"] == []
    assert thumbs(unknown) > 2

    # 搜索词存在时覆盖全部图集，不受打开窗口时定位到的当前图集限制。
    scoped_dir, before, after = ui.run(args.exe, "picker_tree_search_dir",
        open_picker + ui.click(100, "atlas-toggle:Gallery") + ui.click(104, "atlas-choice:Gallery") +
        ui.text_edit(108, "reference-search", "Module5", enter=False), frames=150)
    unchanged(scoped_dir, before, after)
    assert scoped_dir["picker"]["atlas"] == "Gallery"
    assert "asset-choice:" + module_frame(57) in scoped_dir["controls"] and thumbs(scoped_dir) <= 10
    scoped_leaf, before, after = ui.run(args.exe, "picker_tree_search_leaf",
        open_picker + ui.text_edit(104, "reference-search", "Gallery/Module57", enter=False), frames=132)
    unchanged(scoped_leaf, before, after)
    assert scoped_leaf["picker"]["atlas"] == current_atlas
    assert thumbs(scoped_leaf) == 1 and "asset-choice:" + module_frame(57) in scoped_leaf["controls"]

    # 选中搜索结果时只联动左侧树的选中项和展开位置，搜索结果仍覆盖全部图集。
    search_other_atlas = open_picker + ui.text_edit(104, "reference-search", "Gallery/Module57", enter=False)
    selected_other_atlas, before, after = ui.run(args.exe, "picker_search_select_atlas",
        search_other_atlas + ui.click(116, "asset-choice:" + module_frame(57)), frames=142)
    unchanged(selected_other_atlas, before, after)
    assert selected_other_atlas["picker"]["search"] == "Gallery/Module57"
    assert selected_other_atlas["picker"]["atlas"] == module57
    assert "Gallery" in selected_other_atlas["picker"]["expanded"]
    assert thumbs(selected_other_atlas) == 1

    # 点击目录/图集行会取消搜索并切换树筛选；展开箭头本身只改变展开状态。
    tree_clears_search, before, after = ui.run(args.exe, "picker_tree_click_clears_search",
        open_picker + ui.click(100, "atlas-toggle:Gallery") + ui.click(104, "atlas-choice:Gallery") +
        ui.text_edit(108, "reference-search", "Module57", enter=False) +
        ui.click(120, "atlas-choice:Gallery"), frames=138)
    unchanged(tree_clears_search, before, after)
    assert tree_clears_search["picker"]["search"] == ""
    assert tree_clears_search["picker"]["atlas"] == "Gallery"
    assert thumbs(tree_clears_search) > 2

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
    assert copied["picker"]["copyTip"] == "已成功复制：" + copied["clipboard"]
    assert "copy-success-tip" in copied["controls"]
    escaped, before, after = ui.run(args.exe, "picker_escape", choose + key(108, "escape"), frames=120)
    unchanged(escaped, before, after)
    assert not escaped["picker"]["open"]
    entered, before, after = ui.run(args.exe, "picker_enter", choose + key(108, "enter"), frames=120)
    assert entered["dirty"] and before == after and not entered["picker"]["open"]
    assert entered["document"][12]["_spriteFrame"] == {"__uuid__": ui.SPRITE_UUID}
    search_entered, before, after = ui.run(args.exe, "picker_search_enter", search + key(116, "down") + key(120, "enter"), frames=130)
    assert not search_entered["dirty"] and before == after and search_entered["picker"]["open"]
    # 搜索框里回车只刷新结果：焦点留在搜索框，连续两次回车同样不提交。
    search_entered_twice, before, after = ui.run(args.exe, "picker_search_enter_twice",
        search + key(110, "enter") + key(120, "enter"), frames=140)
    assert not search_entered_twice["dirty"] and before == after and search_entered_twice["picker"]["open"]
    assert search_entered_twice["picker"]["search"] == ui.SPRITE_UUID
    assert "asset-choice:" + ui.SPRITE_UUID in search_entered_twice["controls"]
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
    # 主窗口的渲染耗时每次不同，只比较引用弹窗内部的悬停变化。
    outside = difference_outside(ui.OUT / "picker_hover_thumbnail.png", ui.OUT / "picker_hover_atlas.png",
        [tipped["controls"]["asset-choice:" + ui.SPRITE_UUID], other["controls"]["atlas-choice:all"]],
        bounds=tipped["controls"]["reference-window"])
    assert outside is None, outside
    copy_names(args.exe, open_picker, choose, unknown_data)
    open_dir_menu(args.exe, choose)
    readonly_property(args.exe)
    source_sprite_map(args.exe)
    source_sprite_map(args.exe, client_mui=True)
    automatic_zoom(args.exe, open_picker)
    print("All reference picker scenarios passed:", ui.OUT)


if __name__ == "__main__":
    main()
