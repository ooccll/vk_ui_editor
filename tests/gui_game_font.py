"""Verify game-font selection using real ImGui menus, pixels and isolated settings."""
import argparse
import copy
import json
from pathlib import Path
import shutil
import subprocess

from PIL import Image, ImageChops
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_game_font"
PROJECT = OUT / "repo/tools/CocosCreator/project"
PREFABS = PROJECT / "assets/Prefab"
SOURCE = PREFABS / "字体对照.prefab"
OTHER = PREFABS / "Other.prefab"
FONTS = PROJECT / "assets/Fonts"
CLIENT_FONTS = Path(r"G:\HD\sword3-products\client\mui\Fonts\Base")
REGIONS = {}


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def fixture():
    for name in ["HYJinKaiJ.ttf", "fzht_GBK.TTF", "MiSans-Medium.ttf"]:
        target = FONTS / "Base" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(CLIENT_FONTS / name, target)
    write(FONTS / "Base/HYJinKaiJ.ttf.meta", {"uuid": "original-font", "importer": "ttf-font"})
    Image.new("RGBA", (56, 20), (255, 255, 255, 255)).save(FONTS / "digits.png")
    (FONTS / "digits.fnt").write_text(
        'info face="Digits" size=20\ncommon lineHeight=20 base=18 scaleW=56 scaleH=20 pages=1\n'
        'page id=0 file="digits.png"\nchars count=4\n' + "".join(
            f"char id={48+i} x={i*14} y=0 width=12 height=20 xoffset=0 yoffset=0 xadvance=14 page=0 chnl=15\n"
            for i in range(4)), encoding="utf-8")
    write(FONTS / "digits.fnt.meta", {"uuid": "digits-font", "importer": "bitmap-font"})
    data = [{"__type__": "cc.Prefab", "data": {"__id__": 1}},
            {"__type__": "cc.Node", "_name": "Root", "_active": True,
             "_children": [], "_components": [], "_contentSize": {"width": 1600, "height": 900},
             "_anchorPoint": {"x": .5, "y": .5}}]

    def text(name, y, *, rich=False, system=False, font_id=None, bitmap=False, x=400):
        n = len(data)
        data.append({"__type__": "cc.Node", "_name": name, "_active": True,
                     "_parent": {"__id__": 1}, "_children": [], "_components": [],
                     "_contentSize": {"width": 600, "height": 80}, "_anchorPoint": {"x": .5, "y": .5},
                     "_trs": {"array": [x-800, 450-y, 0, 0, 0, 0, 1, 1, 1, 1]}})
        data[1]["_children"].append({"__id__": n})
        comp = {"__type__": "cc.RichText" if rich else "cc.Label", "node": {"__id__": n},
                "_enabled": True, "_fontSize": 30, "_N$fontSize": 30,
                "_lineHeight": 40, "_N$lineHeight": 40, "_N$horizontalAlign": 1,
                "_N$verticalAlign": 1, "_N$overflow": 1, "_N$fontFamily": "Arial",
                "_isSystemFontUsed": system, "_N$string": "0123" if bitmap else "统一字体对照 Abc 0123"}
        comp["_N$font" if rich else "_N$file"] = None if system else {"__uuid__": "digits-font" if bitmap else "original-font"}
        if rich:
            comp["_N$maxWidth"] = 600
            comp["_N$string"] = "<color=#55ffaa>统一字体对照</color> Abc 0123"
        data[n]["_components"].append({"__id__": len(data)})
        data.append(comp)
        if font_id is not None:
            data[n]["_components"].append({"__id__": len(data)})
            data.append({"__type__": "cc.LabelExt", "node": {"__id__": n}, "_enabled": True, "fontID": font_id})
        REGIONS[name] = (x-310, y-60, x+310, y+60)

    text("default", 130)
    text("rich", 260, rich=True)
    text("system", 390, system=True)
    text("private", 520, font_id=-1)
    text("battle", 650, font_id=1)
    text("bitmap", 780, bitmap=True, font_id=0)
    text("explicit_zero", 130, x=1200, font_id=0)
    text("private_rich", 260, x=1200, rich=True, font_id=-1)
    child_node = copy.deepcopy(data[2])
    child_node.update(_name="DynamicText", _parent=None, _components=[{"__id__": 2}])
    child_node["_trs"]["array"][:2] = [400, 60]
    child_label = copy.deepcopy(data[3]); child_label["node"] = {"__id__": 1}
    write(PREFABS / "GameFontChild.prefab", [{"__type__": "cc.Prefab", "data": {"__id__": 1}}, child_node, child_label])
    bind_index = len(data)
    data[1]["_components"].append({"__id__": bind_index})
    data.append({"__type__": "cc.LuaBind", "node": {"__id__": 1}, "_enabled": True,
                 "scriptPath": "Lua/host.lua", "variables": [{"__id__": bind_index+1}]})
    data.append({"__type__": "cc.LuaVariable", "_node": {"__id__": 1}, "name": "container", "type": 0})
    mui = OUT / "repo/client/mui/Lua"
    for path, text in [(mui / "Def/PREFAB_ID.lua", "GameFontChild = 1"),
                       (mui / "Tab/UIPrefabTab.lua", '[1] = {["szFilePath"] = "GameFontChild.prefab.ccreator", ["szPrefabName"] = "GameFontChild"}'),
                       (mui / "host.lua", "UIHelper.AddPrefab(PREFAB_ID.GameFontChild, self.container)")]:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    REGIONS["dynamic"] = (0, 0, 620, 80)
    for path in [SOURCE, OTHER]:
        write(path, data)


def select(frame, style):
    return (hover_click(frame, "menu-view") + hover_click(frame+4, "menu-game-font") +
            hover_click(frame+8, "game-font:"+style))


def capture(frame, name):
    return [{"frame": frame, "op": "preview-save", "path": str(OUT / (name+".png"))},
            {"frame": frame+1, "op": "preview-checkpoint"}]


def run(exe, name, actions, *, backend="gpu", style=None, state=None, restore=False,
        scale=1, extra=(), frames=36):
    script, report = OUT / (name+"_script.json"), OUT / (name+".json")
    write(script, actions)
    before = {path: path.read_bytes() for path in PREFABS.rglob("*.prefab")}
    args = [str(exe), "--no-auto-index", "--ui-scale", str(scale), "--preview-renderer", backend,
            "--shot", str(OUT / (name+"_ui.png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)]
    if not restore:
        args += ["--open", str(SOURCE), "--prefab-root", str(PREFABS)]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    if style:
        args += ["--game-font", style]
    result = subprocess.run(args+list(extra), cwd=ROOT, capture_output=True, timeout=120)
    assert result.returncode == 0, (name, result.stdout.decode("utf-8", errors="replace"), result.stderr.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text("utf-8"))
    assert not [e for e in data["events"] if e.get("error")], (name, data["events"])
    assert all(path.read_bytes() == value for path, value in before.items()), name
    assert not data["dirty"] and all(not w["dirty"] for w in data["workspaces"]), name
    assert all(not e.get("gpuFallback") for e in data["events"] if e["op"] == "preview-checkpoint"), name
    print("PASS", name, flush=True)
    return data


def same(a, b, region=None):
    a, b = Image.open(OUT / (a+".png")).convert("RGBA"), Image.open(OUT / (b+".png")).convert("RGBA")
    if region:
        a, b = a.crop(REGIONS[region]), b.crop(REGIONS[region])
    return ImageChops.difference(a, b).getbbox(alpha_only=False) is None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe
    fixture()
    for backend in ["gpu", "cpu"]:
        run(exe, backend+"_original", capture(3, backend+"_original"), backend=backend)
        for style in ["beiwei", "heiti", "misans"]:
            name = backend+"_"+style
            run(exe, name, capture(3, name), backend=backend, style=style)
            for region in ["private", "private_rich", "battle", "bitmap"]:
                assert same(backend+"_original", name, region), (name, region)
            for region in ["default", "rich", "explicit_zero"]:
                assert same(backend+"_original", name, region) == (style == "beiwei"), (name, region)
            assert not same(backend+"_original", name, "system"), name
        run(exe, backend+"_switch", select(3, "misans") + capture(17, backend+"_live") +
            select(20, "prefab") + capture(34, backend+"_reset"), backend=backend, frames=38)
        assert same(backend+"_live", backend+"_misans")
        assert same(backend+"_reset", backend+"_original")
    for scale in [1.5, 2]:
        name = "menu_"+str(scale)
        run(exe, name, select(3, "heiti")+capture(18, name), scale=scale)
        assert same(name, "gpu_heiti")
    run(exe, "menu_open", hover_click(3, "menu-view") + hover_click(7, "menu-game-font"), frames=14)

    state = OUT / "settings.json"
    state.unlink(missing_ok=True)
    run(exe, "persist", select(3, "misans")+capture(18, "persist"), state=state)
    assert json.loads(state.read_text("utf-8"))["game_font"]["style"] == "misans"
    run(exe, "restore", capture(3, "restore"), state=state, restore=True)
    assert same("persist", "restore")

    missing = run(exe, "missing", select(3, "misans")+capture(18, "missing"),
                  extra=["--game-font-directory", str(OUT / "missing-fonts")])
    assert same("missing", "gpu_original")
    assert any("未找到" in line for page in missing["workspaces"] for line in page["log"])

    run(exe, "custom_directory", capture(3, "custom_directory"), style="misans",
        extra=["--game-font-directory", str(CLIENT_FONTS)])
    assert same("custom_directory", "gpu_misans")

    for style in ["prefab", "misans"]:
        name = "dynamic_"+style
        report = run(exe, name, capture(3, name), style=style, extra=["--lua"])
        assert "dynamic:0" in report["controls"], report["controls"]
    assert not same("dynamic_prefab", "dynamic_misans", "dynamic")

    run(exe, "tabs", [{"frame": 2, "op": "new-tab", "path": str(OTHER)},
        {"frame": 3, "op": "wait-workspace-ready", "tab": 2}] + select(7, "heiti") +
        capture(22, "tabs_second") + [{"frame": 25, "op": "activate-tab", "tab": 1}] +
        capture(29, "tabs_first"), frames=34)
    assert same("tabs_second", "gpu_heiti") and same("tabs_first", "gpu_heiti")
    saved = json.loads(state.read_text("utf-8"))
    saved["game_font"]["style"] = "prefab"
    saved["workspaces"].append({**saved["workspaces"][0], "id": 2, "current": str(OTHER)})
    cold_state = OUT / "cold_settings.json"; write(cold_state, saved)
    run(exe, "cold_tabs", select(3, "heiti") + [{"frame": 17, "op": "activate-tab", "tab": 2},
        {"frame": 18, "op": "wait-workspace-ready", "tab": 2}] + capture(22, "cold_tabs"),
        state=cold_state, restore=True, frames=28)
    assert same("cold_tabs", "gpu_heiti")
    print("PASS all game-font checks: routing, pixels, live reset, DPI, settings, missing files, Lua, cold tabs, no prefab changes")


if __name__ == "__main__":
    main()
