"""Current prefab selection survives clearing search and explicit file reveal."""
import argparse
from pathlib import Path

from PIL import Image

import gui_list_view as gui


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=gui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    gui.OUT = gui.ROOT / "tests/out/gui_list_selection"
    root = gui.OUT / "fixtures"
    target = root / "NewRoad/PanelRoadCollection.prefab"
    gui.write_prefab(target, "大侠之路")
    for i in range(80):
        gui.write_prefab(root / f"NewRoad/Widget{i:03}.prefab", f"Item {i}")
    index = gui.OUT / "search.pbi"
    gui.build_index(index, root=root)

    for directory in (False, True):
        mode = "directory" if directory else "flat"
        setup = gui.hover_click(3, "list-view-directory") if directory else []

        def run(name, actions):
            return gui.run(args.exe, mode + "_" + name, setup + actions + [
                {"frame": 29, "op": "hover", "target": "preview-canvas"},
            ], source=target, root=root, index=index, frames=32)

        def check(name, report):
            assert Path(report["current"]).resolve() == target.resolve()
            selection = report["listSelection"]
            assert selection >= 0, (mode, name, "current prefab has no selection")
            active = next(p for p in report["workspaces"] if p["id"] == report["activeWorkspace"])
            assert Path(active["results"][selection]).resolve() == target.resolve()
            assert not report["directorySelection"] and not report["unsavedPopup"]
            assert not report["dirty"]
            row = report["controls"]["result:PanelRoadCollection"]
            viewport = report["controls"]["results-tree" if directory else "results-table"]
            assert viewport[1] <= row[1] < row[3] <= viewport[3]
            with Image.open(gui.OUT / (mode + "_" + name + ".png")) as shot:
                color = shot.convert("RGB").getpixel((int(row[2] - 6), int((row[1] + row[3]) / 2)))
            assert color == (42, 100, 150), (mode, name, "missing selection highlight", color)

        search = [{"frame": 7, "op": "search", "query": "大侠之路"}]
        check("searched", run("searched", search))
        clear = search + gui.hover_click(12, "search-clear")
        check("cleared", run("cleared", clear))
        scroll = clear + [{"frame": 17, "op": "list-scroll", "results": 1000}]
        offscreen = run("offscreen", scroll)
        assert "choose-file" in offscreen["controls"]
        check("choose_after_clear", run("choose_after_clear", scroll + gui.hover_click(22, "choose-file")))

        # Type-to-select changes the browser selection without opening that prefab.
        other = gui.hover_click(7, "result:PanelRoadCollection") + [
            {"frame": 10, "op": "text", "value": "Widget079"},
        ]
        prior = run("other_selection", other)
        assert Path(prior["current"]).resolve() == target.resolve()
        assert "choose-file" in prior["controls"]
        assert prior["listSelection"] >= 0
        active = next(p for p in prior["workspaces"] if p["id"] == prior["activeWorkspace"])
        assert Path(active["results"][prior["listSelection"]]).stem == "Widget079"
        chosen = run("choose_over_other", other + gui.hover_click(22, "choose-file"))
        check("choose_over_other", chosen)
        assert chosen["imageHash"] == prior["imageHash"]


if __name__ == "__main__":
    main()
