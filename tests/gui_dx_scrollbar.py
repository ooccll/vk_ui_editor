"""Exercise DX ScrollView and Scrollbar bindings through the Inspector."""
import argparse
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_ai_commands import action
from gui_list_view import hover_click


def fixture():
    return [
        {"__type__": "cc.Prefab", "data": ui.ref(1)},
        ui.node("ScrollHost", children=(3, 4), components=(2,)),
        {"__type__": "cc.ScrollView", "node": ui.ref(1), "_enabled": True,
         "_N$content": ui.ref(3), "horizontal": False, "vertical": True},
        ui.node("Content", parent=1),
        ui.node("VerticalTrack", parent=1, children=(6,), components=(5,)),
        {"__type__": "cc.Scrollbar", "node": ui.ref(4), "_enabled": True, "_N$direction": 1},
        ui.node("SliderHandle", parent=4, components=(7,)),
        {"__type__": "cc.Button", "node": ui.ref(6), "_enabled": True},
    ]


def bind(key, text, component):
    return [action(4, "scroll", y=1200)] + hover_click(10, key + ":choose") + \
        ui.text_edit(17, "reference-search", text, enter=False) + \
        hover_click(29, f"node-choice:{component}") + hover_click(36, "reference-confirm") + [action(43, "save")]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    with TemporaryDirectory(prefix="dx_scrollbar_inspector_") as directory:
        ui.OUT = Path(directory)
        os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
        os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ui.OUT / "bridge")
        project = ui.OUT / "Tools/CocosCreator/project_hd"
        ui.PREFABS = project / "assets/Fixtures"
        ui.PREFABS.mkdir(parents=True)
        (project / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}', encoding="utf-8")

        horizontal = "2:/_N$horizontalScrollBar"
        vertical = "2:/_N$verticalScrollBar"
        view, _, saved = ui.run(exe, "dx_scrollview_bind", bind(vertical, "VerticalTrack", 5), data=fixture(), frames=50)
        assert {horizontal + ":choose", vertical + ":choose"} <= view["controls"].keys()
        assert not view["dirty"] and not view["error"], view["error"]
        data = json.loads(saved)
        assert data[2]["_N$verticalScrollBar"] == ui.ref(5) and data[2]["horizontal"] is False

        fields = {"handleButton", "fixedHandleLength", "wheelScrollStep", "decrementButton", "incrementButton", "scrollStep"}
        bar, _, saved = ui.run(exe, "dx_scrollbar_bind", bind("5:/handleButton", "SliderHandle", 7),
                              inspect=4, data=data, frames=50)
        assert {f"5:/{field}" for field in fields} <= bar["controls"].keys()
        assert not bar["dirty"] and not bar["error"], bar["error"]
        data = json.loads(saved)
        assert data[5]["handleButton"] == ui.ref(7) and data[2]["_N$verticalScrollBar"] == ui.ref(5)


if __name__ == "__main__":
    main()
