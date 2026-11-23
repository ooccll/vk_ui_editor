"""Exercise font selection and inspect actual TTF/bitmap specimen pixels."""
import argparse
import json
import os
from pathlib import Path
import shutil
import uuid
from PIL import Image, ImageDraw, ImageFont
import gui_inspector_edit as ui


def resource_id(name):
    return str(uuid.uuid5(uuid.NAMESPACE_URL, "font-picker-" + name))


def key(frame, name):
    return [{"frame": frame, "op": "key", "key": name, "down": True},
            {"frame": frame + 1, "op": "key", "key": name, "down": False}]


def setup():
    ui.OUT = ui.ROOT / "tests/out/gui_font_picker"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    settings = ui.PROJECT / "settings"
    settings.mkdir(exist_ok=True)
    (settings / "project.json").write_text('{}', encoding="utf-8")
    fonts = ui.PROJECT / "assets/Fonts"
    fonts.mkdir(exist_ok=True)
    system_fonts = Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts"
    paths = {}
    for name, source in [("A/Same.ttf", "arial.ttf"), ("B/Same.ttf", "arialbd.ttf"), ("中文字体.ttc", "msyh.ttc")]:
        path = fonts / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if not (system_fonts / source).exists():
            raise RuntimeError(f"Required Windows test font is missing: {source}")
        shutil.copy2(system_fonts / source, path)
        path.with_suffix(path.suffix + ".meta").write_text(json.dumps({"uuid": resource_id(name), "importer": "ttf-font"}), encoding="utf-8")
        paths[name] = path
    glyph_font = ImageFont.truetype(str(system_fonts / "arial.ttf"), 20)
    for name, color, missing_page in [("DigitA.fnt", (245, 245, 245, 255), False),
                                      ("DigitB.fnt", (20, 220, 60, 255), False),
                                      ("MissingPage.fnt", (20, 220, 60, 255), True)]:
        path = fonts / name
        page = path.with_suffix(".png")
        image = Image.new("RGBA", (240, 28), (0, 0, 0, 0))
        draw = ImageDraw.Draw(image)
        lines = ['info face="Digits" size=20', 'common lineHeight=28 base=20 pages=1',
                 f'page id=0 file="{page.name if not missing_page else "NoSuchPage.png"}"', 'chars count=12']
        for index, char in enumerate("0123456789+-"):
            draw.text((index * 20 + 1, 1), char, font=glyph_font, fill=color)
            lines.append(f'char id={ord(char)} x={index * 20} y=0 width=20 height=28 xoffset=0 yoffset=0 xadvance=20 page=0')
        image.save(page)
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        path.with_suffix(".fnt.meta").write_text(json.dumps({"uuid": resource_id(name), "importer": "bitmap-font"}), encoding="utf-8")
        paths[name] = path
    for name, content, importer in [("Corrupt.ttf", b"not-a-font", "ttf-font"),
                                    ("Binary.fnt", b"BMF\x03unsupported", "bitmap-font"),
                                    ("Missing.ttf", None, "ttf-font")]:
        path = fonts / name
        if content is not None:
            path.write_bytes(content)
        path.with_suffix(path.suffix + ".meta").write_text(json.dumps({"uuid": resource_id(name), "importer": importer}), encoding="utf-8")
        paths[name] = path
    return paths


def data():
    result = ui.fixture()
    result[2]["_N$file"] = {"__uuid__": resource_id("DigitA.fnt")}
    result[2]["_isSystemFontUsed"] = False
    return result


OPEN = [{"frame": 2, "op": "scroll", "y": 400}] + ui.click(6, "2:/_N$file")


def choose(name, start=40):
    return ui.text_edit(start, "reference-search", resource_id(name), enter=False) + \
        ui.click(start + 14, "asset-choice:" + resource_id(name)) + ui.click(start + 18, "reference-search-clear")


def unchanged(result, before, after):
    assert before == after and not result["dirty"]
    assert result["document"][2] == data()[2]


def preview_image(name, result):
    rect = result["controls"]["reference-preview"]
    return Image.open(ui.OUT / (name + ".png")).crop(tuple(int(v) for v in rect))


def image_pixels(image):
    return getattr(image, "get_flattened_data", image.getdata)()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    paths = setup()

    def run(name, actions=(), scale=1, source_data=None, frames=240):
        return ui.run(args.exe, name, OPEN + list(actions), scale=scale, frames=frames, data=data() if source_data is None else source_data)

    current, before, after = run("font_current")
    unchanged(current, before, after)
    assert current["pickerPreview"]["font"]["text"] == "0123456789+-"
    assert current["picker"]["samplePreset"] == 3 and current["picker"]["sampleSize"] == 24
    assert "reference-path" not in current["controls"]
    bounds, selected = current["controls"]["reference-choices"], current["controls"]["asset-choice:" + resource_id("DigitA.fnt")]
    assert bounds[1] - 4 <= selected[1] < selected[3] <= bounds[3] + 4
    for scale in [1, 1.5, 2]:
        name = f"font_bitmap_{scale}"
        result, before, after = run(name, choose("DigitB.fnt") + ui.click(100, "reference-details"), scale=scale)
        unchanged(result, before, after)
        font = result["pickerPreview"]["font"]
        assert font["type"] == "位图字体" and font["nativeSize"] == 20 and font["glyphCount"] == 12
        assert not result["pickerPreview"]["loading"] and not result["pickerPreview"]["error"]
        pixels = list(image_pixels(preview_image(name, result).convert("RGB")))
        assert sum(g > 180 and r < 50 and b < 100 for r, g, b in pixels) > 100
        c = result["controls"]
        assert c["reference-current"][2] < c["reference-pending"][0]
        assert c["reference-log"][3] <= c["reference-close"][1]
        assert c["font-preset:0"][2] < c["font-preset:1"][0]
        assert c["font-preset:2"][2] < c["font-preset:3"][0]
    light, before, after = run("font_light", choose("DigitB.fnt") + ui.click(100, "font-background:1"))
    unchanged(light, before, after)
    assert light["picker"]["lightBackground"]
    image = preview_image("font_light", light).convert("RGB")
    assert all(value > 220 for value in image.getpixel((1, 1)))
    assert any(g > 180 and r < 50 and b < 100 for r, g, b in image_pixels(image))
    vector, before, after = run("font_vector", choose("A/Same.ttf"))
    unchanged(vector, before, after)
    assert not vector["pickerPreview"]["error"] and vector["pickerPreview"]["font"]["missing"] == ""
    assert vector["pickerPreview"]["font"]["text"] == "Original"
    assert vector["pickerPreview"]["font"]["type"] == "矢量字体"
    assert sum(min(pixel[:3]) > 180 for pixel in image_pixels(preview_image("font_vector", vector))) > 100
    chinese, before, after = run("font_chinese", choose("中文字体.ttc") + ui.click(120, "font-preset:1"))
    unchanged(chinese, before, after)
    assert not chinese["pickerPreview"]["error"] and not chinese["pickerPreview"]["font"]["missing"]
    assert chinese["pickerPreview"]["font"]["text"] == "中文字体测试"
    assert "reference-preview" in chinese["controls"]
    missing, before, after = run("font_missing_glyphs", choose("DigitB.fnt") + ui.click(100, "font-preset:1"))
    unchanged(missing, before, after)
    assert set(missing["pickerPreview"]["font"]["missing"]) == set("中文字体测试")
    assert "font-missing-glyphs" in missing["controls"] and "reference-preview" not in missing["controls"]
    sticky = choose("DigitB.fnt") + ui.text_edit(100, "font-sample-text", "03+", enter=False) + choose("A/Same.ttf", 130)
    retained, before, after = run("font_custom_sticky", sticky)
    unchanged(retained, before, after)
    assert retained["picker"]["sample"] == retained["pickerPreview"]["font"]["text"] == "03+"
    for size, expected in [(300, 128), (3, 8)]:
        resized, before, after = run(f"font_size_{size}", choose("DigitB.fnt") +
            ui.text_edit(100, "font-sample-size", str(size), enter=False) + ui.click(120, "font-background:0"))
        unchanged(resized, before, after)
        assert resized["picker"]["sampleSize"] == expected
    for filter_index, expected in [(1, 5), (2, 4)]:
        filtered, before, after = run(f"font_filter_{filter_index}", ui.click(100, "font-filter:" + str(filter_index)))
        unchanged(filtered, before, after)
        assert sum(k.startswith("asset-choice:") for k in filtered["controls"]) == expected
    searched, before, after = run("font_path_search", ui.text_edit(100, "reference-search", "Fonts/B", enter=False))
    unchanged(searched, before, after)
    assert "asset-choice:" + resource_id("B/Same.ttf") in searched["controls"]
    assert "asset-choice:" + resource_id("A/Same.ttf") not in searched["controls"]
    cleared, before, after = run("font_search_clear", ui.text_edit(100, "reference-search", "Same.ttf", enter=False) +
        ui.click(120, "reference-search-clear"))
    unchanged(cleared, before, after)
    assert cleared["picker"]["search"] == "" and cleared["picker"]["pending"] == {"__uuid__": resource_id("DigitA.fnt")}
    for target, expected in [("reference-copy-path", str(paths["DigitB.fnt"]).replace("/", "\\")),
                             ("reference-copy-uuid", resource_id("DigitB.fnt"))]:
        # The success tip lasts two seconds; capture shortly after the click,
        # rather than 120 more frames later (which can outlive it at 60 Hz).
        copied, before, after = run("font_" + target, choose("DigitB.fnt") + ui.click(100, "reference-details") + ui.click(120, target), frames=132)
        unchanged(copied, before, after)
        assert copied["clipboard"] == expected
        assert copied["picker"]["copyTip"] == "已成功复制：" + expected
        assert "copy-success-tip" in copied["controls"]
    cancelled, before, after = run("font_cancel", choose("DigitB.fnt") + ui.click(100, "reference-close"))
    unchanged(cancelled, before, after)
    assert not cancelled["picker"]["open"]
    escaped, before, after = run("font_escape", choose("DigitB.fnt") + key(100, "escape"))
    unchanged(escaped, before, after)
    confirmed, before, after = run("font_confirm", choose("DigitB.fnt") + ui.click(100, "reference-confirm"))
    assert before == after and confirmed["dirty"] and confirmed["document"][2]["_N$file"] == {"__uuid__": resource_id("DigitB.fnt")}
    vector_font, before, after = run("font_switch_to_vector", choose("A/Same.ttf") + ui.click(100, "reference-confirm"))
    assert before == after and vector_font["document"][2]["_N$file"] == {"__uuid__": resource_id("A/Same.ttf")}
    assert "2:/@enableBold:label" in vector_font["controls"] and "2:/_spacingX:label" not in vector_font["controls"]
    doubled, _, _ = run("font_double", ui.text_edit(40, "reference-search", resource_id("DigitB.fnt"), enter=False) +
        ui.click(54, "asset-choice:" + resource_id("DigitB.fnt")) + ui.click(56, "asset-choice:" + resource_id("DigitB.fnt")))
    assert doubled["dirty"] and not doubled["picker"]["open"]
    entered, _, _ = run("font_enter", choose("DigitB.fnt") + key(100, "enter"))
    assert entered["dirty"] and not entered["picker"]["open"]
    # 搜索框里回车只刷新结果，不选中也不关窗；连续两次回车同样如此。
    search_entered, _, _ = run("font_search_enter",
        ui.text_edit(100, "reference-search", resource_id("DigitB.fnt"), enter=False) +
        key(120, "enter") + key(132, "enter"))
    assert search_entered["picker"]["open"] and search_entered["picker"]["search"] == resource_id("DigitB.fnt")
    assert "asset-choice:" + resource_id("DigitB.fnt") in search_entered["controls"]
    navigated, before, after = run("font_keyboard", key(100, "down"))
    unchanged(navigated, before, after)
    assert navigated["picker"]["pending"] == {"__uuid__": resource_id("DigitB.fnt")}
    empty_ref, before, after = run("font_clear_reference", ui.click(100, "reference-clear") + ui.click(110, "reference-confirm"))
    assert before == after and empty_ref["dirty"] and empty_ref["document"][2]["_N$file"] is None
    blank, before, after = run("font_blank_sample", ui.click(100, "font-sample-text") + key(104, "ctrl+a") + key(108, "backspace"))
    unchanged(blank, before, after)
    assert blank["picker"]["sample"] == "" and not blank["pickerPreview"]["font"]["hasGlyphs"]
    rapid, before, after = run("font_latest_request", choose("A/Same.ttf") + choose("DigitB.fnt", 70))
    unchanged(rapid, before, after)
    assert rapid["pickerPreview"]["font"]["type"] == "位图字体" and rapid["pickerPreview"]["font"]["text"] == "0123456789+-"
    for filename in ["MissingPage.fnt", "Binary.fnt", "Corrupt.ttf", "Missing.ttf"]:
        failed, before, after = run("font_error_" + filename, choose(filename))
        unchanged(failed, before, after)
        assert failed["pickerPreview"]["error"] and not failed["pickerPreview"]["loading"]
    failed_confirm, before, after = run("font_error_confirm", choose("MissingPage.fnt") + ui.click(130, "reference-confirm"))
    assert before == after and failed_confirm["dirty"] and failed_confirm["document"][2]["_N$file"] == {"__uuid__": resource_id("MissingPage.fnt")}
    rich_data = data()
    rich_data[2] = {"__type__": "cc.RichText", "node": ui.ref(1), "_enabled": True,
        "_string": "<color=#ff0000>Original</color><br/>123", "_fontSize": 24,
        "_N$font": {"__uuid__": resource_id("A/Same.ttf")}, "_maxWidth": 300, "_lineHeight": 28}
    rich, _, _ = ui.run(args.exe, "font_richtext", [{"frame": 2, "op": "scroll", "y": 400}] +
        ui.click(6, "2:/_N$font") + ui.click(100, "font-filter:2"), frames=240, data=rich_data)
    assert rich["picker"]["fontFilter"] == 0
    assert rich["pickerPreview"]["font"]["text"] == "Original\n123"
    assert all(resource_id(name) not in str(rich["controls"]) for name in ["DigitA.fnt", "DigitB.fnt"])
    print("All font picker scenarios passed:", ui.OUT)


if __name__ == "__main__":
    main()
