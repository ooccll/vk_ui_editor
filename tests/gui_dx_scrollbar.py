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


def test_scroll(exe, vertical, fixed, fits=False):
    data = fixture()
    data[2].update(vertical=vertical, horizontal=not vertical)
    data[2]["_N$verticalScrollBar" if vertical else "_N$horizontalScrollBar"] = ui.ref(5)
    data[5].update(handleButton=ui.ref(7), fixedHandleLength=fixed, scrollStep=15, wheelScrollStep=30,
                   decrementButton=ui.ref(9), incrementButton=ui.ref(11))
    data[5]["_N$direction"] = int(vertical)
    data[4]["_children"] += [ui.ref(8), ui.ref(10)]
    for i in (8, 10):
        data.extend([ui.node("Arrow" + str(i), parent=4, components=(i+1,)),
                     {"__type__": "cc.Button", "node": ui.ref(i), "_enabled": True}])
    data[1]["_components"].append(ui.ref(12))
    data.append({"__type__": "cc.Mask", "node": ui.ref(1), "_enabled": True, "_type": 0})
    data[3]["_children"].append(ui.ref(13))
    data.extend([ui.node("Text", parent=3, components=(14,)),ui.label(13,"Scroll preview")])
    length = 140 if fits else 600
    for i, cross, along, pos in [(1,240,200,0),(3,240,length,0),(4,24,160,0),
                                 (6,24,30,0),(8,24,18,90),(10,24,18,-90)]:
        node = data[i]
        node["_contentSize"].update(width=cross if vertical else along, height=along if vertical else cross)
        node["_trs"]["array"][1 if vertical else 0] = pos
    data[4]["_trs"]["array"][0 if vertical else 1] = 90
    data[3]["_trs"]["array"][1 if vertical else 0] = (200-length)/2 * (1 if vertical else -1)
    def mouse(frame, op, node, fraction=.5):
        return action(frame, op, target="canvas-node", id=node, **({"y":fraction} if vertical else {"x":fraction}))
    def press(frame, node, fraction=.5):
        return [mouse(frame-1,"hover",node,fraction),mouse(frame,"click",node,fraction),
                mouse(frame+1,"release",node,fraction)]
    def toggle(frame):
        return hover_click(frame,"preview-display-options") + hover_click(frame+6,"dx-scroll-preview") + [
            action(frame+10,"click",target="preview-view",x=.04,y=.96),
            action(frame+11,"release",target="preview-view",x=.04,y=.96)]
    actions = [action(3,"tree-checkpoint")] + toggle(5) + [action(20,"scroll-checkpoint")]
    if not fits:
        actions += press(25,10) + [action(29,"scroll-checkpoint"),mouse(31,"hover",1),
            action(33,"wheel",ticks=-1),action(36,"scroll-checkpoint")]
        actions += press(40,4,.83) + [action(43,"tree-checkpoint"),action(44,"scroll-checkpoint")]
        actions += [mouse(46,"hover",6),mouse(47,"click",6),mouse(50,"hover",4,.98),
            mouse(53,"release",4,.98),action(56,"scroll-checkpoint")]
        actions += press(61,8) + [action(65,"scroll-checkpoint"),mouse(67,"hover",1),
            action(68,"key",key="ctrl"),action(70,"wheel",ticks=1),action(72,"key",key="ctrl",down=False),
            action(75,"scroll-checkpoint")]
    actions += toggle(80) + [action(96,"scroll-checkpoint"),action(98,"tree-checkpoint")]
    report, before, after = ui.run(exe, "scroll_%d_%d_%d" % (vertical,fixed,fits),actions,data=data,frames=101)
    states = [e for e in report["events"] if e["op"]=="scroll-checkpoint"]
    assert states[0]["enabled"] and not states[-1]["enabled"], states
    assert before == after and not report["dirty"] and not report["canUndo"], states
    trees = [e for e in report["events"] if e["op"]=="tree-checkpoint"]
    assert trees[0]["imageHash"] == trees[-1]["imageHash"] and trees[0]["document"] == trees[-1]["document"]
    assert states[-1]["bars"] == []
    if fits:
        assert not states[0]["bars"]
        return
    assert trees[0]["imageHash"] != trees[1]["imageHash"], "masked content did not scroll into view"
    bars = [s["bars"][0] for s in states[:-1]]
    assert abs(bars[0]["size"]-(30 if fixed else 160/3)) < 1e-5, bars
    offsets = [b["offset"] for b in bars]
    assert offsets[:4] == [0,15,45,245], offsets
    assert offsets[4:] == [400,385,385] and states[-2]["zoom"] > states[-3]["zoom"], offsets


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
        test_scroll(exe, True, True)
        test_scroll(exe, False, False)
        test_scroll(exe, True, False, fits=True)
        ui.PREFABS = ui.OUT / "Tools/CocosCreator/project/assets/Fixtures"
        ui.PREFABS.mkdir(parents=True)
        vk, _, _ = ui.run(exe, "vk_scroll_menu", hover_click(5,"preview-display-options"), data=fixture())
        assert "dx-scroll-preview" not in vk["controls"]


if __name__ == "__main__":
    main()
