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


def fixture():
    label = ui.label(1, "MMMM")
    label["_N$overflow"] = 1
    return [{"__type__": "cc.Prefab", "data": ui.ref(1)},
            ui.node("Caption", components=(LABEL, EXT)),
            label,
            {"__type__": "cc.LabelExt", "node": ui.ref(1), "_enabled": True, "fontID": -1}]


def capture(frame, name):
    return act(frame, "preview-save", path=str(ui.OUT / (name + ".png")))


def run(exe, name, actions=(), data=None, backend="gpu"):
    actions = list(actions)
    return ui.run(
        exe, name, actions, data=fixture() if data is None else data,
        frames=max((action["frame"] for action in actions), default=5) + 10,
        extra=("--preview-renderer", backend, "--preview-text-backend", "native",
               "--preview-state", '{"show_background":false}'),
    )


def count_color(name, red=False, green=False, blue=False):
    with Image.open(ui.OUT / (name + ".png")) as image:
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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(prefix="dx-label-") as directory:
        setup(Path(directory), args.creator_project)
        test_schemes(args.exe.resolve(), args.creator_project)


if __name__ == "__main__":
    main()
