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
from gui_add_component import choose as choose_component
from gui_list_view import hover_click


LABEL = 2
EXT = 3
FONT_SCHEME = f"{EXT}:/fontSchemeId"
COLOR_SCHEME = f"{EXT}:/fontSchemeColorName"
FONT_FIELDS = ("_fontSize", "_N$file", "_isSystemFontUsed")
FONT_UUID = "82000000-0000-4000-8000-000000000001"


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
        ("[7]\nName=标题\nFontID=0\nSize=0\nColor=red\nBorderColor=green\nBorderSize=2\n"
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
    if creator_project:
        import _winapi
        _winapi.CreateJunction(str(creator_project / "packages"), str(ui.PROJECT / "packages"))
        engine = ui.PROJECT.parent / "engine"
        engine.mkdir()
        (engine / "package.json").write_text('{"version":"2.4.9"}', encoding="utf-8")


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
        return sum(
            a >= 128 and all(c >= 160 if high else c <= 80 for c, high in zip((r, g, b), channels))
            for r, g, b, a in image.convert("RGBA").get_flattened_data()
        )


def test_schemes(exe, creator_project):
    original = fixture()
    baseline, before, after = run(exe, "appearance_defaults", [capture(5, "manual")], data=original)
    assert before == after and not baseline["dirty"]
    assert FONT_SCHEME in baseline["controls"] and COLOR_SCHEME in baseline["controls"]
    actions = [act(3, "scroll", y=1500)] + hover_click(8, FONT_SCHEME) + hover_click(15, FONT_SCHEME + ":option:7 标题")
    actions += [capture(18, "scheme"), act(20, "layout-checkpoint")]
    actions += hover_click(26, COLOR_SCHEME) + hover_click(33, COLOR_SCHEME + ":option:gold")
    actions += [capture(39, "named"), act(43, "undo"), act(46, "tree-checkpoint"),
                act(49, "redo"), act(52, "save")]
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

    clear = [act(3, "scroll", y=1500)] + hover_click(8, FONT_SCHEME) + hover_click(15, FONT_SCHEME + ":option:None")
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
    pick += hover_click(16, key + ":entry:Register")
    pick += [capture(23, "base_locale"), act(27, "undo"), act(30, "tree-checkpoint"), act(34, "redo"), act(39, "save")]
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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path)
    parser.add_argument("--stage", choices=("appearance", "localization"))
    args = parser.parse_args()
    with TemporaryDirectory(prefix="dx-label-") as directory:
        setup(Path(directory), args.creator_project)
        exe = args.exe.resolve()
        if args.stage in (None, "appearance"):
            test_schemes(exe, args.creator_project)
        if args.stage in (None, "localization"):
            test_localization(exe, args.creator_project)


if __name__ == "__main__":
    main()
