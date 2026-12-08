"""Query saved prefab references from the GUI while browsing only a subdirectory."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_list_view import hover_click


def fixture(name, script, kind):
    return [{"__type__": "cc.Prefab", "data": ui.ref(1)},
            ui.node(name, children=(2,)), ui.node("Item", 1, (3, 4)),
            {"__type__": "cc.LuaBind", "node": ui.ref(2), "scriptPath": script},
            {"__type__": kind, "node": ui.ref(2), "_enabled": True}]


def main():
    exe = ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"
    with TemporaryDirectory(prefix="prefab-usage-") as folder:
        ui.OUT = Path(folder)
        ui.PROJECT = ui.OUT / "Tools/CocosCreator/project_hd"
        root = ui.PROJECT / "assets/Prefab"
        ui.PREFABS = root / "A"
        ui.PREFABS.mkdir(parents=True)
        (root / "B").mkdir()
        (ui.PROJECT / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}', "utf-8")
        (root / "B/Other.prefab").write_text(json.dumps(fixture("Other", "Shared/Panel.lua", "cc.ButtonExt")), "utf-8")
        (root / "B/Broken.prefab").write_text("[broken", "utf-8")
        data = fixture("Working", "Shared/Panel.lua", "cc.Button")
        for case, query, switches, expected in (
            ("lua", "SHARED\\Panel", [], ["A/Working.prefab", "B/Other.prefab", "Broken.prefab"]),
            ("component", "Button", hover_click(16, "usage-component"), ["A/Working.prefab", "Broken.prefab"]),
            ("current", "LuaBind", hover_click(16, "usage-component") + hover_click(21, "usage-current"),
             ["A/Working.prefab"]),
            ("no_hits", "Unknown", hover_click(16, "usage-component"), ["Broken.prefab"]),
        ):
            actions = hover_click(5, "menu-tools") + hover_click(11, "menu-prefab-usage") + switches
            actions += ui.text_edit(28, "usage-query", query, enter=False) + hover_click(40, "usage-start")
            actions += hover_click(65, "usage-copy")
            report, before, after = ui.run(exe, case, actions, data=data, frames=73)
            assert "usage-copy-confirmed" in report["controls"], (case, "复制操作没有成功")
            copied = report["clipboard"]
            assert before == after and not report["dirty"]
            for file in ("A/Working.prefab", "B/Other.prefab", "Broken.prefab"):
                assert (file in copied) == (file in expected), (case, copied)
            if case != "no_hits":
                assert "Working/Item" in copied
            if case == "lua":
                assert "Other/Item" in copied and "Shared/Panel.lua" in copied


if __name__ == "__main__":
    main()
