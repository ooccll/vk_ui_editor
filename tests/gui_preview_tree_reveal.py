"""Preview mouse selection reveals tree rows without centering or retaining focus."""
import argparse
import json
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_move_gizmo import skeleton_node
from gui_workspace_tabs import key


def fixture(nested=False):
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Root")]
    parent = 1
    if nested:
        parent = len(data)
        data.append(ui.node("Branch", parent=1))
        data[1]["_children"].append(ui.ref(parent))
    targets = []
    for i in range(75):
        node_id = len(data)
        node = ui.node(f"Row {i:02} " + "long name " * 12, parent=parent)
        data[parent]["_children"].append(ui.ref(node_id))
        data.append(node)
        node["_contentSize"].update(width=0, height=0)
        if i in (0, 35, 74):
            node["_components"] = [ui.ref(len(data))]
            data.append(ui.label(node_id, f"Target {i}"))
            node["_contentSize"].update(width=120, height=50)
            node["_trs"]["array"][0] = (-220, 0, 220)[len(targets)]
            targets.append(node_id)
    return data, targets


def preview_click(report, node_id, frame=12, button=0):
    bounds = skeleton_node(report, node_id)["bounds"]
    view, size, zoom, pan = (report[k] for k in ("controls", "imageSize", "zoom", "pan"))
    view = view["preview-view"]
    x = (view[0] + view[2]) / 2 + pan[0] + (bounds["left"] + bounds["width"] / 2 - size[0] / 2) * zoom
    y = (view[1] + view[3]) / 2 + pan[1] + (bounds["top"] + bounds["height"] / 2 - size[1] / 2) * zoom
    return [{"frame": frame - 1, "op": "pointer", "x": x, "y": y},
            {"frame": frame, "op": "pointer", "x": x, "y": y, "down": True, "button": button},
            {"frame": frame + 1, "op": "pointer", "x": x, "y": y, "down": False, "button": button}]


def scroll(frame, y, x=0):
    return {"frame": frame, "op": "tree-scroll", "x": x, "y": y}


def assert_visible(report, node_id):
    row = report["controls"][f"node-row:{node_id}"]
    viewport = report["controls"]["node-tree-viewport"]
    assert viewport[1] <= row[1] < row[3] <= viewport[3], (row, viewport)
    assert report["selected"] == node_id
    assert report["nodeTree"]["ensureVisibleFrames"] == 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_preview_tree_reveal"
    ui.PREFABS = ui.OUT / "project/assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)

    for scale in (1, 1.5, 2):
        data, (first, middle, last) = fixture()

        def run(name, actions=(), source_data=None):
            original = data if source_data is None else source_data
            # The default-enabled move gizmo covers the selected node's center;
            # these clicks exercise selection/reveal, not manipulation of its handle.
            setup = hover_click(2, "menu-view") + hover_click(6, "menu-move-tool")
            selection_actions = [dict(action, frame=action["frame"] + 8) for action in actions]
            report, before, after = ui.run(args.exe, f"{name}_{scale}", setup + selection_actions, data=original,
                                          inspect=None, scale=scale, frames=48)
            assert not report["moveGizmo"]["enabled"]
            assert before == after and report["document"] == original
            assert not report["dirty"] and not report["canUndo"]
            assert report["nodeTree"]["ensureVisibleFrames"] == 0
            return report

        # Shot mode preselects the middle target and opens the root; explicitly collapse it.
        baseline = run("baseline")
        opened = baseline
        for button in (0, 1):
            actions = hover_click(4, "node-arrow:1") + preview_click(baseline, last, button=button)
            if button:
                actions += key(20, "escape")
            revealed = run(f"collapsed_bottom_button_{button}", actions)
            assert_visible(revealed, last)
            assert revealed["nodeTree"]["open"]["1"]
            assert revealed["nodeTree"]["scroll"][1] > 0
            assert revealed["focusPanel"] == 2 and not revealed["nodeTree"]["focused"]
            assert revealed["zoom"] == baseline["zoom"] and revealed["pan"] == baseline["pan"]

        below = run("below", [scroll(8, 0, 70)] + preview_click(baseline, last))
        assert_visible(below, last)
        assert below["nodeTree"]["scroll"][0] == 70
        above = run("above", [scroll(8, 100000)] + preview_click(baseline, first))
        assert_visible(above, first)
        assert above["nodeTree"]["scroll"][1] < below["nodeTree"]["scroll"][1]

        row = opened["controls"][f"node-row:{middle}"]
        viewport = opened["controls"]["node-tree-viewport"]
        for edge in ("top", "bottom"):
            target = middle if edge == "top" else last
            target_row = opened["controls"][f"node-row:{target}"]
            position = (target_row[1] + target_row[3]) / 2 - viewport[1 if edge == "top" else 3]
            setup = [scroll(8, position)]
            partial = run("partial_before_" + edge, setup)
            partial_row = partial["controls"][f"node-row:{target}"]
            boundary = partial["controls"]["node-tree-viewport"][1 if edge == "top" else 3]
            assert partial_row[1] < boundary < partial_row[3], (partial_row, boundary)
            fixed = run("partial_after_" + edge, setup + preview_click(baseline, target))
            assert_visible(fixed, target)

        position = row[1] - viewport[1] - 80 * scale
        setup = [scroll(8, position, 70)]
        visible_before = run("visible_before", setup)
        visible_after = run("visible_after", setup + preview_click(baseline, middle))
        assert_visible(visible_after, middle)
        assert visible_after["nodeTree"]["scroll"] == visible_before["nodeTree"]["scroll"]

        selected = preview_click(baseline, last)
        manual = run("manual_scroll_after_selection", selected + [scroll(20, 0)])
        assert manual["selected"] == last and manual["nodeTree"]["scroll"][1] == 0
        repeated = run("repeat_selection", selected + [scroll(20, 0)] + preview_click(baseline, last, 26))
        assert_visible(repeated, last)

        nested, nested_targets = fixture(nested=True)
        nested_base = run("nested_baseline", source_data=nested)
        nested_result = run("nested_reveal", hover_click(4, "node-arrow:2") + hover_click(8, "node-arrow:1") +
                            preview_click(nested_base, nested_targets[-1], 16), nested)
        assert_visible(nested_result, nested_targets[-1])
        assert nested_result["nodeTree"]["open"]["1"] and nested_result["nodeTree"]["open"]["2"]
        # Middle-click focuses the canvas without selecting again or revealing the collapsed branch.
        back = preview_click(nested_base, nested_targets[-1], 8) + key(12, "enter") + key(16, "backspace") + [
            scroll(22, 0)] + hover_click(24, "node-arrow:2") + preview_click(nested_base, nested_targets[-1], 28, button=2) + key(32, "backspace")
        returned = run("nested_keyboard_return", back, nested)
        assert_visible(returned, nested_targets[-1])
        assert returned["nodeTree"]["focused"] and returned["focusPanel"] == 3

        blank = [dict(action, y=0.15) for action in hover_click(20, "preview-view", x=0.1)]
        cleared = run("clear_selection", selected + blank + [scroll(25, 0)])
        assert cleared["selected"] == -1 and cleared["nodeTree"]["scroll"][1] == 0

        other = ui.PREFABS / "Other.prefab"
        other.write_text(json.dumps(data), encoding="utf-8")
        switched = run("switch_document", selected + [{"frame": 13, "op": "open", "path": str(other)}])
        assert switched["selected"] == -1 and switched["nodeTree"]["scroll"][1] == 0
        assert switched["current"] == str(other)

    print("All preview tree reveal GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
