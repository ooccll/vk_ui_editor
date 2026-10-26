"""Real reference clicks reveal and flash tree rows without changing selection."""
import argparse
import copy
import json
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_node_reference import COMPONENT, TARGET, fixture as reference_fixture

LUA = "10:/_node"


def fixture():
    data = reference_fixture()
    data[1]["_components"] = [ui.ref(4), ui.ref(13), ui.ref(14)]
    data[14]["_N$barSprite"] = ui.ref(17)
    data[1]["_children"] = [ui.ref(6)]
    data[6]["_children"] = [ui.ref(8)]
    data[8]["_parent"] = ui.ref(6)
    data[6]["_name"] = data[8]["_name"] = "同名节点"
    # Push the actual target below the viewport, under a collapsed ancestor.
    for i in range(70):
        index = len(data)
        data.append(ui.node(f"Filler {i:02}", parent=6))
        data[6]["_children"].insert(0, ui.ref(index))
    return data


def checkpoints(report):
    return [e["tree"] for e in report["events"] if e["op"] == "tree-checkpoint"]


def visible(report, node=8):
    row, viewport = (report["controls"][key] for key in (f"node-row:{node}", "node-tree-viewport"))
    assert viewport[1] <= row[1] < row[3] <= viewport[3], (row, viewport)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_reference_reveal"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    data = fixture()

    def run(name, actions=(), original=None, scale=1, docked=True, scroll=0, frames=48, ids=None, changed=False):
        original = data if original is None else original
        prefix = (hover_click(3, "back") + hover_click(8, "inspector-toggle") +
                  [{"frame": 12, "op": "inspect", "id": 1}]) if docked else []
        prefix += hover_click(17, "1:section") + [{"frame": 22, "op": "scroll", "y": scroll}]
        result, before, after = ui.run(args.exe, name, prefix + list(actions), inspect=1,
                                     data=original, scale=scale, frames=frames)
        assert before == after
        if not changed:
            assert result["document"] == original
            assert not result["dirty"] and not result["canUndo"]
        assert result["selected"] == 1 and result["nodeTree"]["selectedNodes"] == (ids or [1])
        assert result["inspector"] and "10:/name" in result["controls"]
        return result

    def field_scroll(layout, field):
        bounds = layout["controls"]["inspector-content"]
        return max(0, layout["controls"][field][1] - bounds[1] - (bounds[3] - bounds[1]) * 0.4)

    def click_reveal(frame=32, field=LUA):
        return hover_click(frame, field) + [{"frame": frame + 7, "op": "tree-checkpoint"}]

    def revealed(result, node=8):
        visible(result, node)
        state = checkpoints(result)[-1]
        assert state["selected"] == 1 and state["anchor"] == 1
        flash = state["referenceReveal"]
        assert flash["node"] == node and not flash["pending"] and 0 < flash["alpha"] <= 1, flash
        assert result["inspectorDocked"] and not result["picker"]["open"]

    for scale in (1, 1.5, 2):
        baseline = run(f"layout_{scale}", scale=scale, frames=27)
        scroll = field_scroll(baseline, LUA)
        assert not baseline["nodeTree"]["open"]["1"]
        result = run(f"collapsed_nested_{scale}", click_reveal(),
                     scale=scale, scroll=scroll)
        revealed(result)
        assert result["zoom"] == baseline["zoom"] and result["pan"] == baseline["pan"]
        assert result["nodeTree"]["open"]["1"] and result["nodeTree"]["open"]["6"]

    baseline = run("layout", frames=27)
    lua_scroll = field_scroll(baseline, LUA)
    for field, name in ((TARGET, "node_reference"), (COMPONENT, "component_owner")):
        result = run(name, click_reveal(field=field), scroll=field_scroll(baseline, field))
        revealed(result)

    deep = copy.deepcopy(data)
    parent = 6
    for i in range(18):
        index = len(deep)
        deep.append(ui.node(f"Deep {i}", parent=parent))
        deep[parent]["_children"] = [ui.ref(index)]
        parent = index
    deep[parent]["_children"] = [ui.ref(8)]
    deep[8]["_parent"] = ui.ref(parent)
    result = run("deep_horizontal_reveal", click_reveal(), original=deep, scroll=lua_scroll)
    revealed(result)
    label, viewport = (result["controls"][k] for k in ("node:8", "node-tree-viewport"))
    assert viewport[0] <= label[0] < viewport[2] and result["nodeTree"]["scroll"][0] > 0

    inactive = copy.deepcopy(data)
    inactive[8]["_active"] = False
    revealed(run("inactive_node", click_reveal(), original=inactive, scroll=lua_scroll))

    result = run("only_on_release", [{"frame": 31, "op": "hover", "target": LUA},
        {"frame": 32, "op": "click", "target": LUA}, {"frame": 33, "op": "tree-checkpoint"},
        {"frame": 35, "op": "release", "target": LUA}, {"frame": 42, "op": "tree-checkpoint"}], scroll=lua_scroll)
    assert checkpoints(result)[0]["referenceReveal"]["node"] == -1
    revealed(result)

    legacy = run("legacy_layout", docked=False, frames=27)
    result = run("legacy_auto_dock", click_reveal(), docked=False, scroll=field_scroll(legacy, LUA))
    revealed(result)
    assert result["zoom"] == legacy["zoom"] and result["pan"] == legacy["pan"]
    result = run("legacy_copy_after_dock", ui.copy_text(32, LUA), docked=False, scroll=field_scroll(legacy, LUA))
    assert result["clipboard"] == "同名节点", result["clipboard"]

    result = run("clear_search", ui.text_edit(25, "node-search", "Filler", enter=False) + click_reveal(38),
                 scroll=lua_scroll, frames=52)
    revealed(result)
    assert result["nodeTree"]["query"] == ""

    lifetime = click_reveal() + [{"frame": 41, "op": "wait", "ms": 300},
                               {"frame": 43, "op": "tree-checkpoint"}]
    lifetime += click_reveal(46) + [{"frame": 55, "op": "wait", "ms": 1100},
                                  {"frame": 57, "op": "tree-checkpoint"},
                                  {"frame": 60, "op": "tree-scroll", "y": 0}]
    result = run("repeat_fade_free_scroll", lifetime, scroll=lua_scroll, frames=66)
    first, fading, repeated, expired = [s["referenceReveal"] for s in checkpoints(result)]
    assert 0 < fading["alpha"] < first["alpha"], (first, fading)
    assert repeated["flashStarted"] > first["flashStarted"] and repeated["alpha"] > fading["alpha"]
    assert expired["node"] == -1 and expired["alpha"] == 0
    assert result["nodeTree"]["scroll"][1] == 0

    for name, value in (("null", None), ("invalid", ui.ref(99999))):
        invalid = copy.deepcopy(data)
        invalid[10]["_node"] = value
        result = run(name, click_reveal(), original=invalid, scroll=lua_scroll)
        assert checkpoints(result)[-1]["referenceReveal"]["node"] == -1

    # Text selection is still handled by InputText; moving away and back while
    # held must not turn into a click when releasing over the original field.
    result = run("drag_text_no_reveal", [
        {"frame": 31, "op": "hover", "target": LUA},
        {"frame": 32, "op": "click", "target": LUA},
        {"frame": 33, "op": "hover", "target": LUA + ":choose"},
        {"frame": 34, "op": "hover", "target": LUA},
        {"frame": 35, "op": "release", "target": LUA},
        {"frame": 39, "op": "tree-checkpoint"}], scroll=lua_scroll)
    assert checkpoints(result)[-1]["referenceReveal"]["node"] == -1

    # Multi-selection must survive a reference ping, including its anchor.
    multi = hover_click(23, "node-arrow:1") + [{"frame": 25, "op": "key", "key": "ctrl", "down": True}] + hover_click(27, "node:6") + [
        {"frame": 30, "op": "key", "key": "ctrl", "down": False},
        {"frame": 32, "op": "key", "key": "shift", "down": True}] + hover_click(34, "node:1") + [
        {"frame": 37, "op": "key", "key": "shift", "down": False},
        {"frame": 39, "op": "scroll", "y": lua_scroll}, {"frame": 41, "op": "tree-checkpoint"}]
    result = run("multi_selection", multi + click_reveal(44), scroll=lua_scroll, frames=58, ids=[1, 6])
    before, after = checkpoints(result)
    assert before["selectedNodes"] == after["selectedNodes"] and before["anchor"] == after["anchor"]
    visible(result)

    # Deleted objects invalidate the highlight immediately, before its timer expires.
    result = run("target_deleted", click_reveal() + hover_click(41, "node:8", button=1) +
                 hover_click(46, "node-delete") + [{"frame": 49, "op": "tree-checkpoint"},
                 {"frame": 51, "op": "inspect", "id": 1}], scroll=lua_scroll, frames=57, changed=True)
    assert result["document"][8] is None and result["dirty"]
    assert checkpoints(result)[-1]["referenceReveal"]["node"] == -1

    # Switching documents must invalidate the old token even when IDs match.
    other = ui.PREFABS / "Other.prefab"
    other.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    result = run("document_switch", click_reveal() + [{"frame": 41, "op": "open", "path": str(other)},
                 {"frame": 44, "op": "inspect", "id": 1}, {"frame": 46, "op": "tree-checkpoint"}],
                 scroll=lua_scroll, frames=52)
    assert checkpoints(result)[-1]["referenceReveal"]["node"] == -1
    print("All node reference reveal GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
