"""DX Button Inspector and disk round trips in an isolated product layout."""
import argparse
import json
import os
import shutil
import subprocess
import re
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_list_view import hover_click


def fixture():
    label = ui.label(3, "Caption")
    label.update({"_isSystemFontUsed": False, "_N$file": {"__uuid__": FONT}})
    return [{"__type__": "cc.Prefab", "data": ui.ref(1)},
            ui.node("Button", components=(2,), children=(3, 5)),
            {"__type__": "cc.Button", "node": ui.ref(1), "_enabled": True, "clickEvents": []},
            ui.node("Caption", parent=1, components=(4,)), label,
            ui.node("Glow", parent=1, components=(6,)),
            {"__type__": "cc.SFX", "node": ui.ref(5), "_enabled": True, "pssPath": ""}]


FONT = "edd874ab-0650-4a9e-a412-20c91fbec997"


def run(name, actions=(), data=None):
    return ui.run(EXE, name, list(actions), data=fixture() if data is None else data,
                  frames=max((a["frame"] for a in actions), default=5) + 10)


def act(frame, op, **kwargs):
    return {"frame": frame, "op": op, **kwargs}


def export_binary(data, key):
    source = ui.PREFABS / "Roundtrip.prefab"
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    schema = (ui.ROOT / "gui_imgui/inspector_schema_data.h").read_text("utf-8")
    defaults = json.loads(re.search(r'R"COMPS\((.*?)\)COMPS"', schema, re.S)[1])
    request = ui.OUT / "request.json"
    request.write_text(json.dumps({"prefab": str(source), "cache_dir": str(ui.OUT / "cache"),
                                   "defaults": defaults}), encoding="utf-8")
    result = subprocess.run(["node", str(ui.ROOT / "tools/ccreator_export.js"), str(request)],
                            capture_output=True, encoding="utf-8", check=False)
    response = json.loads(result.stdout)
    assert response["ok"], response
    plugin = ui.PROJECT / "packages/creator-luacpp-support"
    subprocess.run([plugin / "bin/flatc.exe", "-t", "--strict-json", "--defaults-json", "-o", ui.OUT,
                    plugin / "CreatorReader.fbs", "--", response["binary_path"]], check=True, capture_output=True)
    def walk(value):
        if isinstance(value, dict):
            if key in value: yield value[key]
            for child in value.values(): yield from walk(child)
        if isinstance(value, list):
            for child in value: yield from walk(child)
    return next(walk(json.loads((ui.OUT / "Roundtrip.prefab.json").read_text("utf-8"))))


def test_label():
    key = "2:/labelTransTarget"
    idle, before, after = run("label_defaults")
    assert key + ":choose" in idle["controls"] and before == after
    assert "2:/normalFontSchemeId" not in idle["controls"]
    actions = hover_click(5, key + ":choose") + hover_click(12, "node-choice:3") + hover_click(19, "reference-confirm")
    actions += hover_click(27, "2:/normalFontSchemeId") + hover_click(34, "2:/normalFontSchemeId:option:7  标题")
    actions += [act(42, "undo"), act(44, "tree-checkpoint"), act(47, "redo"), act(50, "save")]
    report, _, after = run("label_bind_scheme", actions)
    reverted = next(e["document"] for e in report["events"] if e["op"] == "tree-checkpoint")
    assert reverted[2]["labelTransTarget"] == ui.ref(3) and "normalFontSchemeId" not in reverted[2]
    saved = json.loads(after)
    assert saved[2]["normalFontSchemeId"] == 7 and not report["error"]
    if NATIVE:
        trans = export_binary(saved, "transObject")
        assert trans["labelTarget"] == "Caption" and trans["fontSchemes"]["normalId"] == 7, trans
    reopened, _, _ = run("label_reopen", data=saved)
    assert reopened["propertyLabels"][key + ":value"] == "Caption"
    assert reopened["propertyLabels"]["2:/normalFontSchemeId:value"] == "7  标题"
    clear = hover_click(5, key + ":choose") + hover_click(12, "node-choice:None") + hover_click(19, "reference-confirm")
    report, _, after = run("label_clear", clear + [act(28,"save")], saved)
    assert json.loads(after)[2]["normalFontSchemeId"] == -1 and json.loads(after)[2]["labelTransTarget"] is None


def test_sfx():
    toggle = "2:/buttonSFXEnabled"
    slot = "2:/hoverSFX"
    actions = hover_click(5, toggle) + hover_click(12, slot + ":choose")
    actions += hover_click(19, "node-choice:5") + hover_click(26, "reference-confirm") + [act(35,"save")]
    report, _, after = run("sfx_bind", actions)
    saved = json.loads(after)
    assert saved[2]["hoverSFX"] == ui.ref(5) and saved[2]["buttonSFXEnabled"] and not report["error"]
    if NATIVE:
        assert export_binary(saved, "stateSFX")["slots"] == ["", "Glow", "", ""]
    report, _, after = run("sfx_disable_retain", hover_click(5,toggle) + [act(12,"save")], saved)
    disabled = json.loads(after)
    assert disabled[2]["hoverSFX"] == ui.ref(5) and not disabled[2]["buttonSFXEnabled"]
    report, _, _ = run("sfx_reopen", hover_click(5,toggle), disabled)
    assert report["propertyLabels"][slot + ":value"] == "Glow"
    invalid = fixture()
    invalid[2]["buttonSFXEnabled"] = True
    invalid[6]["_enabled"] = False
    actions = hover_click(5,slot + ":choose") + hover_click(12,"node-choice:5") + hover_click(19,"reference-confirm")
    report, before, after = run("sfx_disabled_target", actions, invalid)
    assert report["document"] == invalid and before == after and not report["dirty"]


def main():
    global EXE, NATIVE
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path, help="Use this DX project's original exporter and FlatBuffers schema")
    args = parser.parse_args()
    NATIVE = args.creator_project
    EXE = args.exe.resolve()
    os.environ.setdefault("PREFAB_TEST_DISABLE_SFX_WARMUP", "1")
    with TemporaryDirectory(prefix="dx-button-") as root:
        ui.OUT = Path(root)
        ui.PROJECT = ui.OUT / "Tools/CocosCreator/project_hd"
        ui.PREFABS = ui.PROJECT / "assets/Fixtures"
        ui.PREFABS.mkdir(parents=True)
        (ui.PROJECT / "settings").mkdir()
        (ui.PROJECT / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}')
        (ui.PROJECT / "settings/creator-luacpp-support.json").write_text('{"path":"../../../JX3Native/ui"}')
        resources = ui.OUT / "JX3Native/ui"
        schemes = resources / "Scheme/Elem/Font.ini"
        schemes.parent.mkdir(parents=True)
        schemes.write_bytes("[7]\r\nName=标题\r\nFontID=0\r\nColor=white\r\n".encode("gb18030"))
        (schemes.parent / "fontlist.ini").write_text("[0]\nName=Caption\nFile=Fonts/Caption.ttf\nSize=16\n")
        (schemes.parent / "Color.txt").write_text("white 255 255 255\nblack 0 0 0\n")
        fonts = resources / "Fonts"
        fonts.mkdir()
        shutil.copyfile(Path(os.environ["WINDIR"]) / "Fonts/arial.ttf", fonts / "Caption.ttf")
        (fonts / "Caption.ttf.meta").write_text(json.dumps({"uuid": FONT, "importer":"ttf-font"}))
        shutil.copytree(fonts, ui.PROJECT / 'assets/Fonts')
        if NATIVE:
            import _winapi
            _winapi.CreateJunction(str(NATIVE / "packages"), str(ui.PROJECT / "packages"))
            engine = ui.PROJECT.parent / "engine"
            engine.mkdir()
            (engine / "package.json").write_text('{"version":"2.4.9"}')
        test_label()
        test_sfx()


if __name__ == "__main__":
    main()
