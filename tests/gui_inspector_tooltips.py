"""Exercise immediate Chinese property tips using real ImGui hover events and screenshots."""
import argparse
from pathlib import Path
from PIL import Image, ImageChops
import gui_inspector_edit as gui

OUT = gui.ROOT / "tests" / "out" / "gui_tooltips"


def hover(target, start=8, end=360):
    return [{"frame": frame, "op": "hover", "target": target} for frame in range(start, end)]


def scenario(exe, name, target, data, inspect=1, setup=(), scale=1, lifecycle=False):
    def run(suffix, actions):
        result, before, after = gui.run(exe, name + suffix, list(setup) + actions, inspect=inspect,
                                        scale=scale, frames=360, data=data)
        assert before == after and not result["dirty"] and result["document"] == data
        return result

    visible = run("_visible", hover(target))
    assert "property-tooltip" in visible["controls"], (name, visible["controls"])
    rect = visible["controls"]["property-tooltip"]
    png = Image.open(OUT / (name + "_visible.png")).convert("RGB")
    x0, y0, x1, y1 = rect
    assert 0 <= x0 < x1 <= png.width and 0 <= y0 < y1 <= png.height, (name, rect, png.size)
    assert x1 - x0 <= 360 * scale + 2
    if lifecycle:
        baseline = run("_idle", hover("panel-title"))
        immediate = run("_immediate", hover(target, 359, 360))
        gone = run("_gone", hover(target, 8, 200) + hover("panel-title", 200, 360))
        assert "property-tooltip" in immediate["controls"], "tooltip must appear on the first hovered frame"
        assert all("property-tooltip" not in r["controls"] for r in [baseline, gone]), name
        box = (max(0, int(x0) - 8), max(0, int(y0) - 8), min(png.width, int(x1) + 8), min(png.height, int(y1) + 8))
        idle_png = Image.open(OUT / (name + "_idle.png")).convert("RGB")
        gone_png = Image.open(OUT / (name + "_gone.png")).convert("RGB")
        assert ImageChops.difference(png.crop(box), idle_png.crop(box)).getbbox(), "tooltip must actually draw"
        assert not ImageChops.difference(idle_png.crop(box), gone_png.crop(box)).getbbox(), "tooltip must disappear"
    return rect


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=gui.ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    gui.OUT = OUT
    gui.PROJECT = OUT / "project"
    gui.PREFABS = gui.PROJECT / "assets" / "Prefab"
    gui.PREFABS.mkdir(parents=True, exist_ok=True)
    data = gui.fixture()
    data[1]["_components"] = []
    for scale in [1, 1.5, 2]:
        for narrow in [False, True]:
            setup = [{"frame": 2, "op": "panel", "width": 200 * scale}] if narrow else []
            rect = scenario(args.exe, f"size_{scale}_{narrow}", "1:/_contentSize:label", data,
                            setup=setup, scale=scale, lifecycle=True)
            assert rect[3] - rect[1] > 1.5 * 19 * scale, "Size explanation must wrap"
            widget_setup = setup + [{"frame": 3, "op": "scroll", "y": 350 * scale}]
            for target, label in [("3:/@isAlignLeft:label", "left"), ("3:/_left", "offset")]:
                scenario(args.exe, f"widget_{label}_{scale}_{narrow}", target, gui.widget_fixture(8),
                         inspect=8, setup=widget_setup, scale=scale)
    for target, label in [("1:/@position:label", "position"), ("1:/_anchorPoint:label", "anchor")]:
        scenario(args.exe, label, target, data)
    for component, target, label, scroll in [
            (2, "2:/_fontSize:label", "label", 350), (12, "12:/_spriteFrame:label", "sprite", 350),
            (4, "4:/bFirstOnEnter:label", "lua", 350), (3, "3:/_target:label", "widget_target", 350),
            (3, "3:/alignMode:label", "widget_mode", 350)]:
        data = gui.fixture()
        data[1]["_components"] = [gui.ref(component)]
        scenario(args.exe, label, target, data, setup=[{"frame": 3, "op": "scroll", "y": scroll}])
    data = gui.fixture()
    data[1]["_components"] = [gui.ref(2)]
    data[2]["_N$cacheMode"] = 2
    scenario(args.exe, "label_multiline", "2:/_N$cacheMode:label", data,
             setup=[{"frame": 3, "op": "scroll", "y": 650}])
    print("All tooltip GUI scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
