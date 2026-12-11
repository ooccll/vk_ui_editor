"""Round-trip DX Label inspector settings and check the rendered text."""
import argparse
import json
import os
import shutil
from pathlib import Path
from tempfile import TemporaryDirectory

from PIL import Image

import gui_inspector_edit as ui
from gui_dx_button import act, export_binary
from gui_add_component import choose as choose_component, fixture as empty_node
from gui_list_view import hover_click


LABEL = 2
EXT = 3
FONT_SCHEME = f"{EXT}:/fontSchemeId"
COLOR_SCHEME = f"{EXT}:/fontSchemeColorName"
FONT_FIELDS = ("_fontSize", "_N$file", "_isSystemFontUsed")
FONT_UUID = "82000000-0000-4000-8000-000000000001"
BITMAP_UUID = "82000000-0000-4000-8000-000000000002"
BITMAP_DOTS_UUID = "82000000-0000-4000-8000-000000000003"
AUTO_ETC = f"{EXT}:/autoEtc"
AUTO_TIP = f"{EXT}:/autoTip"


def setup(root, creator_project):
    ui.OUT = root
    ui.PROJECT = root / "Tools/CocosCreator/project_hd"
    ui.PREFABS = ui.PROJECT / "assets/Fixtures"
    ui.PREFABS.mkdir(parents=True)
    (ui.PROJECT / "settings").mkdir()
    (ui.PROJECT / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}', encoding="utf-8")
    (ui.PROJECT / "settings/creator-luacpp-support.json").write_text(
        '{"path":"../../../JX3Native/ui"}', encoding="utf-8"
    )
    resources = root / "JX3Native/ui"
    elem = resources / "Scheme/Elem"
    elem.mkdir(parents=True)
    (elem / "Font.ini").write_bytes(
        ("[0]\nName=正文\nFontID=0\nSize=0\nColor=white\n"
         "[7]\nName=标题\nFontID=0\nSize=0\nColor=red\nBorderColor=green\nBorderSize=2\n"
         "ProjectionColor=blue\nProjectionSize=5\n").encode("gb18030")
    )
    (elem / "fontlist.ini").write_text(
        "[0]\nName=Caption\nFile=Fonts/Caption.ttf\nSize=48\n", encoding="utf-8"
    )
    (elem / "Color.txt").write_text(
        "name\tr\tg\tb\nred\t255\t0\t0\ngreen\t0\t255\t0\nblue\t0\t0\t255\n"
        "gold\t255\t255\t0\nwhite\t255\t255\t255\nblack\t0\t0\t0\n", encoding="utf-8"
    )
    write_string_table(resources, {"Register": "MM", "Empty": "Base", "Rich": "<size=36>MMM</size>"})
    write_string_table(root / "JX3Native/i18n/en_US/ui",
                       {"Register": "MMMMMMMM", "Empty": "", "Rich": "<size=36>MMMMMMMM</size>"})
    fonts = resources / "Fonts"
    fonts.mkdir()
    shutil.copyfile(Path(os.environ["WINDIR"]) / "Fonts/arialbd.ttf", fonts / "Caption.ttf")
    (fonts / "Caption.ttf.meta").write_text(json.dumps({"uuid": FONT_UUID, "importer": "ttf-font"}), encoding="utf-8")
    shutil.copytree(fonts, ui.PROJECT / "assets/Fonts")
    write_bitmap_font(ui.PROJECT / "assets/Fonts")
    if creator_project:
        import _winapi
        _winapi.CreateJunction(str(creator_project / "packages"), str(ui.PROJECT / "packages"))
        engine = ui.PROJECT.parent / "engine"
        engine.mkdir()
        (engine / "package.json").write_text('{"version":"2.4.9"}', encoding="utf-8")


def write_bitmap_font(fonts):
    with Image.new("RGBA", (24, 14)) as atlas:
        atlas.paste((255, 255, 255, 255), (0, 0, 9, 13))
        for x in (12, 15, 18):
            atlas.paste((255, 255, 255, 255), (x, 9, x + 2, 11))
        atlas.save(fonts / "Fixture.png")
    font = fonts / "Fixture.fnt"
    font.write_text(
        'info face="Fixture" size=24\ncommon lineHeight=24 base=20\npage id=0 file="Fixture.png"\nchars count=2\n'
        'char id=65 x=0 y=0 width=9 height=13 xoffset=0 yoffset=0 xadvance=10 page=0\n'
        'char id=8230 x=12 y=8 width=8 height=4 xoffset=0 yoffset=9 xadvance=9 page=0\n', encoding="utf-8")
    font.with_suffix(".fnt.meta").write_text(json.dumps({"uuid": BITMAP_UUID, "importer": "bitmap-font"}), encoding="utf-8")
    dots = fonts / "Dots.fnt"
    dots.write_text(
        'info face="Dots" size=24\ncommon lineHeight=24 base=20\npage id=0 file="Fixture.png"\nchars count=2\n'
        'char id=65 x=0 y=0 width=9 height=13 xoffset=0 yoffset=0 xadvance=10 page=0\n'
        'char id=46 x=12 y=8 width=2 height=4 xoffset=0 yoffset=9 xadvance=3 page=0\n', encoding="utf-8")
    dots.with_suffix(".fnt.meta").write_text(json.dumps({"uuid": BITMAP_DOTS_UUID, "importer": "bitmap-font"}), encoding="utf-8")


def write_string_table(resource_root, rows):
    table = resource_root / "Scheme/Case/string_ui.txt"
    table.parent.mkdir(parents=True, exist_ok=True)
    source = "ID\tLength\tString\n"
    source += "".join(f"{key}\t0\t{value}\n" for key, value in rows.items())
    table.write_text(source, encoding="utf-8")


def fixture():
    label = ui.label(1, "MMMM")
    label["_N$overflow"] = 1
    return [{"__type__": "cc.Prefab", "data": ui.ref(1)},
            ui.node("Caption", components=(LABEL, EXT)),
            label,
            {"__type__": "cc.LabelExt", "node": ui.ref(1), "_enabled": True, "fontID": -1}]


def capture(frame, name):
    return act(frame, "preview-save", path=str(ui.OUT / (name + "_pixels.png")))


def key(frame, value):
    return [act(frame, "key", key=value, down=True), act(frame + 1, "key", key=value, down=False)]


def run(exe, name, actions=(), data=None, backend="gpu", locale=""):
    actions = list(actions)
    return ui.run(
        exe, name, actions, data=fixture() if data is None else data,
        frames=max((action["frame"] for action in actions), default=5) + 10,
        extra=("--preview-renderer", backend, "--preview-text-backend", "native",
               "--preview-state", json.dumps({"show_background": False, "dx_locale": locale})),
    )


def count_color(name, red=False, green=False, blue=False):
    with Image.open(ui.OUT / (name + "_pixels.png")) as image:
        channels = (red, green, blue)
        rgba = image.convert("RGBA")
        pixels = getattr(rgba, "get_flattened_data", rgba.getdata)()
        return sum(
            a >= 128 and all(c >= 160 if high else c <= 80 for c, high in zip((r, g, b), channels))
            for r, g, b, a in pixels
        )


def test_creation(exe, creator_project):
    actions = choose_component("cc.Label") + [act(22, "tree-checkpoint"), act(25, "undo"),
        act(29, "tree-checkpoint"), act(33, "redo"), act(38, "save")]
    report, _, after = run(exe, "new_label_with_extension", actions, data=empty_node())
    added, undone = [e["document"] for e in report["events"] if e["op"] == "tree-checkpoint"]
    assert [c["__type__"] for c in added[3:]] == ["cc.Label", "cc.LabelExt"]
    assert added[4]["fontSchemeId"] == 0 and added[4]["node"] == ui.ref(1)
    assert undone == empty_node()
    assert not report["dirty"] and json.loads(after)[4]["fontSchemeId"] == 0
    if creator_project:
        assert export_binary(json.loads(after), "fontScheme")["schemeId"] == 0

    previous = empty_node()
    previous[1]["_components"] = [ui.ref(3)]
    previous.append({"__type__": "cc.LabelExt", "node": ui.ref(1), "_enabled": True})
    reused, _, _ = run(exe, "new_label_reuses_legacy_extension", choose_component("cc.Label"), data=previous)
    assert [c["__type__"] for c in reused["document"][3:]] == ["cc.LabelExt", "cc.Label"]
    assert reused["document"][3] == previous[3]

    indirect, _, _ = run(exe, "new_outline_creates_label_extension",
                         choose_component("cc.LabelOutline"), data=empty_node())
    assert [c["__type__"] for c in indirect["document"][3:]] == ["cc.Label", "cc.LabelExt", "cc.LabelOutline"]


def test_schemes(exe, creator_project):
    original = fixture()
    baseline, before, after = run(exe, "appearance_defaults", [capture(5, "manual")], data=original)
    assert before == after and not baseline["dirty"]
    assert FONT_SCHEME in baseline["controls"] and COLOR_SCHEME in baseline["controls"]
    assert all(f"{field}:clear" not in baseline["controls"] for field in (FONT_SCHEME, COLOR_SCHEME))
    actions = [act(3, "scroll", y=1500)] + ui.text_edit(8, FONT_SCHEME, "7 标", enter=False)
    actions += hover_click(18, FONT_SCHEME + ":choice:7")
    actions += [capture(22, "scheme"), act(24, "layout-checkpoint")]
    actions += hover_click(30, COLOR_SCHEME + ":choose") + [act(36, "wait", ms=950)]
    actions += ui.text_edit(42, "dx-font-search", "#FFFF00", enter=False)
    actions += hover_click(51, "dx-font-color-row:gold") + hover_click(57, "dx-font-use-color")
    actions += [capture(64, "named"), act(68, "undo"), act(71, "tree-checkpoint"),
                act(74, "redo"), act(77, "save")]
    result, _, saved_bytes = run(exe, "appearance_choose", actions, data=original)
    saved = json.loads(saved_bytes)
    assert saved[LABEL] == original[LABEL]
    assert saved[EXT]["fontSchemeId"] == 7 and saved[EXT]["fontSchemeColorName"] == "gold"
    locked = next(e["propertyLabels"] for e in result["events"] if e["op"] == "layout-checkpoint")
    for field in FONT_FIELDS:
        assert locked.get(f"{LABEL}:/{field}:locked") == "true", locked
    checkpoint = next(e for e in result["events"] if e["op"] == "tree-checkpoint")
    assert checkpoint["document"][EXT].get("fontSchemeColorName", "") == ""
    assert count_color("manual", red=True, green=True, blue=True) > 0
    assert count_color("scheme", red=True) > count_color("manual", red=True, green=True, blue=True)
    assert count_color("scheme", green=True) > 0 and count_color("scheme", blue=True) > 0
    assert count_color("named", red=True, green=True) > 0
    assert count_color("named", red=True) == 0

    reopened, before, after = run(exe, "appearance_reopen", [capture(5, "reopened")], data=saved, backend="cpu")
    assert before == after and not reopened["dirty"] and count_color("reopened", red=True, green=True) > 0
    assert reopened["propertyLabels"][FONT_SCHEME + ":value"] == "7 标题"
    assert reopened["propertyLabels"][COLOR_SCHEME + ":value"] == "gold"

    clear = [act(3, "scroll", y=1500)] + ui.clear_text(8, FONT_SCHEME)
    report, _, cleared_bytes = run(
        exe, "appearance_clear_scheme", clear + [capture(18, "color_only"), act(22, "save")], data=saved
    )
    cleared = json.loads(cleared_bytes)
    assert all(f"{LABEL}:/{field}:locked" not in report["propertyLabels"] for field in FONT_FIELDS)
    assert cleared[LABEL] == original[LABEL]
    assert cleared[EXT]["fontSchemeId"] == -1 and cleared[EXT]["fontSchemeColorName"] == "gold"
    assert 0 < count_color("color_only", red=True, green=True) < count_color("named", red=True, green=True)
    assert count_color("color_only", green=True) == count_color("color_only", blue=True) == 0

    if creator_project:
        scheme = export_binary(saved, "fontScheme")
        assert scheme["schemeId"] == 7 and scheme["colorOverride"] == {"r": 255, "g": 255, "b": 0, "a": 255}, scheme
        assert export_binary(saved, "fontName") == "Fonts/Caption.ttf"
        assert export_binary(saved, "fontSize") == 48


def test_color_picker(exe):
    data = fixture()
    data[EXT].update(fontSchemeId=7, fontSchemeColorName="gold")
    color_table = ui.OUT / "JX3Native/ui/Scheme/Elem/Color.txt"
    original_table = color_table.read_bytes()

    actions = [act(3, "scroll", y=1500)] + hover_click(8, COLOR_SCHEME + ":choose")
    actions += [act(13, "wait", ms=950), act(17, "layout-checkpoint")]
    actions += ui.text_edit(22, "dx-font-search", "0, 0, 255", enter=False)
    actions += hover_click(31, "dx-font-color-row:blue")
    actions += [act(35, "layout-checkpoint"), act(36, "tree-checkpoint")]
    actions += hover_click(41, "dx-font-title-close") + [act(45, "tree-checkpoint")]
    actions += hover_click(49, COLOR_SCHEME + ":current") + [act(54, "wait", ms=950)]
    actions += ui.text_edit(58, "dx-font-search", "blue", enter=False)
    actions += hover_click(67, "dx-font-color-row:blue")
    actions += [act(70, "click", target="dx-font-color-row:blue"), act(71, "pointer", x=-1, y=-1, down=False)]
    actions += [act(76, "layout-checkpoint"), act(77, "tree-checkpoint"), act(80, "save")]
    report, _, after = run(exe, "appearance_color_picker", actions, data=data)

    opened, browsed, closed = [event["controls"] for event in report["events"] if event["op"] == "layout-checkpoint"]
    assert "dx-font-selected-color:gold" in opened
    assert "dx-font-selected-color:blue" in browsed and "dx-font-color-row:gold" not in browsed
    assert "dx-font-title-close" not in closed
    pending, cancelled, applied = [event for event in report["events"] if event["op"] == "tree-checkpoint"]
    assert all(event["document"] == data and not event["dirty"] for event in (pending, cancelled))
    expected = json.loads(after)
    assert applied["document"] == expected and applied["dirty"]
    assert expected[EXT] == {**data[EXT], "fontSchemeColorName": "blue"}
    assert expected[:EXT] == data[:EXT] and not report["error"]
    assert color_table.read_bytes() == original_table

    clear = [act(3, "scroll", y=1500)] + ui.click(8, COLOR_SCHEME)
    clear += key(10, "ctrl+a") + key(12, "backspace") + ui.click(16, FONT_SCHEME)
    clear += [capture(21, "scheme_color_fallback"), act(25, "undo"), act(28, "tree-checkpoint"),
              act(31, "redo"), act(35, "save")]
    result, _, cleared_bytes = run(exe, "appearance_clear_color", clear, data=expected)
    reverted = next(event for event in result["events"] if event["op"] == "tree-checkpoint")
    assert reverted["document"] == expected and not reverted["dirty"]
    assert json.loads(cleared_bytes)[EXT] == {**data[EXT], "fontSchemeColorName": ""}
    assert result["propertyLabels"][COLOR_SCHEME + ":value"] == ""
    assert count_color("scheme_color_fallback", red=True) > 0


def test_scheme_input(exe):
    data = fixture()
    data[EXT].update(fontSchemeId=7, fontSchemeColorName="gold")

    actions = [act(3, "scroll", y=1500)] + ui.copy_text(8, FONT_SCHEME)
    actions += ui.text_edit(20, FONT_SCHEME, "正 文", enter=False)
    actions += [act(26, "layout-checkpoint"), act(27, "tree-checkpoint")]
    actions += key(30, "escape") + [act(34, "layout-checkpoint")]
    actions += ui.text_edit(38, FONT_SCHEME, "正 文", enter=False)
    actions += key(45, "down") + key(48, "enter") + [act(52, "tree-checkpoint")]
    actions += ui.click(56, FONT_SCHEME) + key(59, "ctrl+a") + key(62, "ctrl+v")
    actions += [act(66, "layout-checkpoint")] + key(69, "enter") + [act(75, "save")]
    result, _, after = run(exe, "appearance_filter_and_keyboard", actions, data=data)

    matching, cancelled, pasted = [e for e in result["events"] if e["op"] == "layout-checkpoint"]
    assert matching["propertyLabels"][FONT_SCHEME + ":query"] == "正 文"
    assert cancelled["propertyLabels"][FONT_SCHEME + ":query"] == "7 标题"
    assert cancelled["propertyLabels"][FONT_SCHEME + ":value"] == "7 标题"
    assert pasted["propertyLabels"][FONT_SCHEME + ":query"] == "7 标题"
    searching, selected = [e["document"][EXT] for e in result["events"] if e["op"] == "tree-checkpoint"]
    assert result["clipboard"] == "7 标题"
    assert searching == data[EXT] and selected == {**data[EXT], "fontSchemeId": 0}
    assert json.loads(after)[EXT] == data[EXT] and not result["error"]

    data[EXT]["fontSchemeId"] = 999
    actions = [act(3, "scroll", y=1500), act(5, "layout-checkpoint")]
    actions += ui.text_edit(8, FONT_SCHEME, "没有匹配的方案", enter=False) + key(17, "enter")
    actions += [act(21, "tree-checkpoint")] + ui.clear_text(26, FONT_SCHEME) + [act(38, "save")]
    result, _, after = run(exe, "appearance_clear_missing_scheme", actions, data=data)
    stale = next(e for e in result["events"] if e["op"] == "layout-checkpoint")["propertyLabels"]
    assert stale[FONT_SCHEME + ":value"] in {"999（方案不可用）", "999 (Unavailable)"}
    unchanged = next(e["document"] for e in result["events"] if e["op"] == "tree-checkpoint")
    assert unchanged == data
    assert json.loads(after)[EXT] == {**data[EXT], "fontSchemeId": -1}


def test_color_input(exe):
    data = fixture()
    data[EXT].update(fontSchemeId=7, fontSchemeColorName="gold")
    actions = [act(3, "scroll", y=1500)] + ui.text_edit(8, COLOR_SCHEME, "  BLUE  ")
    actions += [act(19, "tree-checkpoint")] + ui.text_edit(23, COLOR_SCHEME, "red", enter=False)
    actions += key(30, "escape") + [act(35, "tree-checkpoint")]
    actions += ui.text_edit(39, COLOR_SCHEME, "missing-color")
    result, _, _ = run(exe, "appearance_color_input", actions, data=data)

    expected = {**data[EXT], "fontSchemeColorName": "blue"}
    assert [e["document"][EXT] for e in result["events"] if e["op"] == "tree-checkpoint"] == [expected, expected]
    assert result["document"][EXT] == expected and result["error"]
    assert result["propertyLabels"][COLOR_SCHEME + ":value"] == "blue"


def text_width(name):
    with Image.open(ui.OUT / (name + "_pixels.png")) as image:
        bounds = image.convert("RGBA").getchannel("A").getbbox()
        return 0 if bounds is None else bounds[2] - bounds[0]


def test_localization(exe, creator_project):
    original = fixture()
    make = [act(3, "scroll", y=1500)] + choose_component("cc.Localization", 8)
    report, _, _ = run(exe, "localization_add", make, data=original)
    binding = next(i for i, item in enumerate(report["document"]) if item["__type__"] == "cc.Localization")
    assert binding in [ref["__id__"] for ref in report["document"][1]["_components"]]
    unbound = report["document"]
    key = f"{binding}:/key"
    pick = [act(3, "scroll", y=1500)] + hover_click(8, key + ":choose")
    pick += [act(13, "wait", ms=100)] + hover_click(18, "dx-strings-row:Register")
    pick += hover_click(24, "dx-strings-bind")
    pick += [capture(30, "base_locale"), act(34, "undo"), act(37, "tree-checkpoint"), act(41, "redo"), act(46, "save")]
    report, _, saved_bytes = run(exe, "localization_bind", pick, data=unbound)
    saved = json.loads(saved_bytes)
    assert saved[LABEL] == original[LABEL]
    assert saved[binding]["key"] == "Register" and saved[binding]["tablePath"] == "Scheme/Case/string_ui.txt"
    before_undo = next(e["document"] for e in report["events"] if e["op"] == "tree-checkpoint")
    assert not before_undo[binding].get("tablePath") and not before_undo[binding].get("key")
    if creator_project:
        assert export_binary(saved, "textRef") == {"key": "Register", "tablePath": "Scheme/Case/string_ui.txt"}
        assert export_binary(saved, "labelText") == "MM"

    change_locale = hover_click(5, "preview-language-menu") + hover_click(12, "preview-locale:en_US")
    change_locale += [capture(20, "translated_locale")]
    translated, before, after = run(exe, "localization_switch", change_locale, data=saved)
    assert not translated["dirty"] and before == after and translated["document"] == saved
    run(exe, "localization_fallback", [capture(5, "fallback_locale")], data=saved, locale="fr_FR")
    assert text_width("base_locale") == text_width("fallback_locale")
    assert 0 < text_width("base_locale") < text_width("translated_locale")

    base_table = ui.OUT / "JX3Native/ui/Scheme/Case/string_ui.txt"
    changed = [capture(6, "before_reload"),
               act(9, "external-write-text", path=str(base_table), text="ID\tLength\tString\nRegister\t0\tMMMMMM\n"),
               act(12, "wait", ms=1250), capture(20, "after_reload")]
    refreshed, before, after = run(exe, "localization_resource_reload", changed, data=saved)
    assert not refreshed["dirty"] and before == after
    assert 0 < text_width("before_reload") < text_width("after_reload")
    write_string_table(ui.OUT / "JX3Native/ui", {"Register": "MM", "Empty": "Base", "Rich": "<size=36>MMM</size>"})

    empty = json.loads(saved_bytes)
    empty[binding]["key"] = "Empty"
    run(exe, "localization_empty", [capture(5, "empty_locale")], data=empty, locale="en_US")
    assert text_width("empty_locale") == 0

    clear = [act(3, "scroll", y=1500)] + hover_click(8, key + ":clear")
    result, _, cleared_bytes = run(exe, "localization_clear", clear + [act(16, "save")], data=saved)
    cleared = json.loads(cleared_bytes)
    assert cleared[LABEL] == original[LABEL]
    assert not cleared[binding].get("tablePath") and not cleared[binding].get("key")

    rich = json.loads(saved_bytes)
    rich[LABEL] = {"__type__": "cc.RichText", "node": ui.ref(1), "_enabled": True,
                   "_N$string": "Authored", "_N$fontSize": 22, "_N$lineHeight": 40, "_N$maxWidth": 0}
    rich[binding]["key"] = "Rich"
    viewed, before, after = run(exe, "localization_rich_base", [capture(5, "rich_base")], data=rich, backend="cpu")
    assert not viewed["dirty"] and before == after and viewed["document"][LABEL]["_N$string"] == "Authored"
    run(exe, "localization_rich_translated", [capture(5, "rich_translation")], data=rich, backend="cpu", locale="en_US")
    assert 0 < text_width("rich_base") < text_width("rich_translation")


def set_text(label, value):
    label["_string"] = label["_N$string"] = value


def test_overflow_settings(exe, creator_project):
    initial = fixture()
    initial[LABEL].update({"_N$overflow": 2, "_overflow": 2, "_enableWrapText": True})
    actions = [act(3, "scroll", y=1500)] + hover_click(8, AUTO_TIP)
    actions += [act(14, "tree-checkpoint")]
    actions += hover_click(20, AUTO_ETC) + [act(27, "layout-checkpoint"), act(30, "undo"), act(33, "tree-checkpoint"),
                                          act(37, "redo"), act(42, "save")]
    report, _, after = run(exe, "overflow_switches", actions, data=initial)
    saved = json.loads(after)
    variant, reverted = [e["document"][LABEL] for e in report["events"] if e["op"] == "tree-checkpoint"]
    assert variant == reverted == (initial[LABEL] | {"_autoTip": True})
    assert saved[LABEL]["_autoEtc"] is True and saved[LABEL]["_autoTip"] is True
    assert saved[LABEL]["_N$overflow"] == saved[LABEL]["_overflow"] == 1 and not saved[LABEL]["_enableWrapText"]
    locked = next(e["propertyLabels"] for e in report["events"] if e["op"] == "layout-checkpoint")
    assert locked.get(f"{LABEL}:/_N$overflow:locked") == "true"
    assert "_autoEtc" not in saved[EXT] and "_autoTip" not in saved[EXT]
    if creator_project:
        saved[LABEL].update({"_isSystemFontUsed": False, "_N$file": {"__uuid__": FONT_UUID}})
        assert export_binary(saved, "autoEtc") is True
        assert export_binary(saved, "autoTip") is True
        assert export_binary(saved, "labelText") == initial[LABEL]["_string"]


def pixel_bytes(name):
    with Image.open(ui.OUT / (name + "_pixels.png")) as image:
        return image.tobytes()


def test_overflow_preview(exe):
    no_gizmo = hover_click(5, "menu-view") + hover_click(11, "menu-move-tool")
    hover = no_gizmo + [act(17, "hover", target="preview-view", x=0.5, y=0.5),
                        act(21, "preview-checkpoint")]
    leave = [act(26, "hover", target="preview-language-menu"), act(30, "preview-checkpoint")]

    def verify(name, data, full_text, backend="gpu"):
        result, before, after = run(exe, name, hover + [capture(23, name)] + leave, data=data, backend=backend)
        tooltips = [entry["labelFullTextTip"] for entry in result["events"] if entry["op"] == "preview-checkpoint"]
        assert tooltips == [full_text, ""], (name, tooltips, result.get("previewHoverName"))
        assert not result["dirty"] and before == after and result["document"] == data

    ttf = fixture()
    ttf[1]["_contentSize"].update(width=100, height=45)
    ttf[LABEL].update({"_autoTip": True, "_isSystemFontUsed": False, "_N$file": {"__uuid__": FONT_UUID},
                       "_enableWrapText": False, "_N$horizontalAlign": 0})
    long = "MMMMMMMMMMMM"
    set_text(ttf[LABEL], long)
    verify("overflow_ttf", ttf, long)
    no_flags = json.loads(json.dumps(ttf))
    no_flags[LABEL].pop("_autoTip")
    verify("overflow_ttf_clamp", no_flags, "")
    assert pixel_bytes("overflow_ttf") != pixel_bytes("overflow_ttf_clamp")
    no_flags[LABEL]["_autoEtc"] = True
    verify("overflow_ttf_no_tip", no_flags, "")
    assert pixel_bytes("overflow_ttf") == pixel_bytes("overflow_ttf_no_tip")

    guarded = json.loads(json.dumps(ttf))
    guarded[LABEL]["_enableWrapText"] = True
    verify("overflow_wrap_enabled", guarded, "")
    guarded[LABEL]["_enableWrapText"] = False
    set_text(guarded[LABEL], long + "\n" + long)
    verify("overflow_explicit_newline", guarded, "")
    set_text(guarded[LABEL], long)
    guarded[1]["_components"].append(ui.ref(4))
    guarded.append({"__type__": "cc.Mask", "node": ui.ref(1), "_enabled": True, "_type": 0, "_N$inverted": True})
    verify("overflow_masked", guarded, "")

    bitmap = fixture()
    bitmap[1]["_contentSize"].update(width=44, height=40)
    bitmap[LABEL].update({"_autoTip": True, "_isSystemFontUsed": False, "_N$file": {"__uuid__": BITMAP_UUID},
                          "_enableWrapText": False, "_N$horizontalAlign": 0})
    set_text(bitmap[LABEL], "AAAAAAAAA")
    verify("overflow_bitmap", bitmap, "AAAAAAAAA", backend="cpu")
    assert text_width("overflow_bitmap") > 0
    bitmap[LABEL].pop("_autoTip")
    set_text(bitmap[LABEL], "AAA…")
    verify("overflow_bitmap_expected", bitmap, "", backend="cpu")
    assert pixel_bytes("overflow_bitmap") == pixel_bytes("overflow_bitmap_expected")
    bitmap[LABEL]["_autoTip"] = True
    set_text(bitmap[LABEL], "AAAA")
    verify("overflow_bitmap_fits", bitmap, "")
    bitmap[1]["_contentSize"]["width"] = 7
    verify("overflow_bitmap_suffix_too_wide", bitmap, "AAAA", backend="cpu")
    assert text_width("overflow_bitmap_suffix_too_wide") == 0
    bitmap[1]["_contentSize"]["width"] = 44
    bitmap[LABEL]["_N$file"] = {"__uuid__": BITMAP_DOTS_UUID}
    set_text(bitmap[LABEL], "AAAAAAAAA")
    verify("overflow_bitmap_dots", bitmap, "AAAAAAAAA")
    bitmap[LABEL].pop("_autoTip")
    set_text(bitmap[LABEL], "AAA...")
    verify("overflow_bitmap_dots_expected", bitmap, "")
    assert pixel_bytes("overflow_bitmap_dots") == pixel_bytes("overflow_bitmap_dots_expected")
    assert text_width("overflow_bitmap_dots") > 0

    system = fixture()
    system[1]["_contentSize"].update(width=90, height=45)
    system[LABEL].update({"_autoTip": True, "_enableWrapText": False, "_N$horizontalAlign": 0})
    set_text(system[LABEL], long)
    verify("overflow_system_font", system, "")
    system[EXT]["fontSchemeId"] = 7
    system[1]["_components"].append(ui.ref(4))
    system.append({"__type__": "cc.Localization", "node": ui.ref(1), "_enabled": True,
                   "key": "Register", "tablePath": "Scheme/Case/string_ui.txt"})
    verify("overflow_localized_fit", system, "")
    actions = no_gizmo + hover_click(17, "preview-language-menu") + hover_click(24, "preview-locale:en_US")
    actions += [act(30, "hover", target="preview-view", x=0.5, y=0.5), act(34, "preview-checkpoint")]
    result, before, after = run(exe, "overflow_localized_truncated", actions, data=system)
    checkpoint = next(e for e in result["events"] if e["op"] == "preview-checkpoint")
    assert checkpoint["labelFullTextTip"] == "MMMMMMMM"
    assert not result["dirty"] and before == after


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path)
    parser.add_argument("--stage", choices=("creation", "appearance", "localization", "overflow"))
    args = parser.parse_args()
    with TemporaryDirectory(prefix="dx-label-") as directory:
        setup(Path(directory), args.creator_project)
        exe = args.exe.resolve()
        if args.stage in (None, "creation"):
            test_creation(exe, args.creator_project)
        if args.stage in (None, "appearance"):
            test_schemes(exe, args.creator_project)
            test_color_picker(exe)
            test_scheme_input(exe)
            test_color_input(exe)
        if args.stage in (None, "localization"):
            test_localization(exe, args.creator_project)
        if args.stage in (None, "overflow"):
            test_overflow_settings(exe, args.creator_project)
            test_overflow_preview(exe)


if __name__ == "__main__":
    main()
