"""Node-name filtering through actual ImGui text input and inline clear buttons."""
import argparse
import json
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_node_move import fixture as move_fixture, drag
from gui_node_multiselect import choose
from gui_preview_tree_reveal import preview_click, fixture as long_tree_fixture, assert_visible
from gui_workspace_tabs import key


def fixture():
    data = move_fixture()
    data[14]["_name"] = "目标Target"
    data[16]["_name"] = "目标TARGET"
    return data


def search(frame, query):
    return [{"frame": frame - 1, "op": "hover", "target": "node-search"}] + ui.text_edit(
        frame, "node-search", query, enter=False)


def rows(report):
    return report["nodeTree"]["visibleNodes"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_search"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    other = ui.PREFABS / "Other.prefab"
    other.write_text(json.dumps(fixture()), encoding="utf-8")

    def run(name, actions=(), scale=1, data=None, changed=False, frames=64):
        original = fixture() if data is None else data
        report, before, after = ui.run(args.exe, name, hover_click(3, "back") + list(actions),
            inspect=8, data=original, scale=scale, frames=frames)
        assert before == after, name + ": search/edit wrote the source file"
        if not changed:
            assert report["document"] == original and not report["dirty"] and not report["canUndo"]
        return report

    for scale in (1, 1.5, 2):
        baseline = run(f"baseline_{scale}", scale=scale)
        assert rows(baseline) == [1, 6, 8, 16]
        assert "node-search-clear" not in baseline["controls"]
        for case, query in enumerate(("target", "TaRgEt", "目标")):
            result = run(f"matching_{case}_{scale}", search(8, query), scale=scale)
            assert rows(result) == [14, 16]
            assert result["selected"] == 8 and result["nodeTree"]["open"] == baseline["nodeTree"]["open"]
            controls = result["controls"]
            assert controls["node:14"][0] == controls["node:16"][0], "search results must be flat"
            assert "node:1" not in controls and "node:6" not in controls and "node:8" not in controls
            field, clear = controls["node-search"], controls["node-search-clear"]
            assert field[0] < clear[0] < clear[2] < field[2]
            assert field[1] <= clear[1] < clear[3] <= field[3]
            assert controls["panel-title"][2] <= field[0]
            assert field[2] <= controls["inspector-toggle"][0] or field[3] <= controls["inspector-toggle"][1]
        empty = run(f"no_matches_{scale}", search(8, "absent"), scale=scale)
        assert rows(empty) == [] and empty["selected"] == 8
        parent = run(f"parent_only_{scale}", search(8, "branch"), scale=scale)
        assert rows(parent) == [6]
        for method, clear in (("cross", hover_click(20, "node-search-clear")),
                              ("keyboard", ui.clear_text(20, "node-search"))):
            cleared = run(f"clear_{method}_{scale}", search(8, "target") + clear, scale=scale)
            assert rows(cleared) == rows(baseline)
            assert cleared["nodeTree"]["query"] == "" and "node-search-clear" not in cleared["controls"]
            assert cleared["nodeTree"]["open"] == baseline["nodeTree"]["open"]
        narrow = [{"frame": 6, "op": "panel", "width": 200 * scale}]
        long_query = "目标Target" * 20
        result = run(f"narrow_long_{scale}", narrow + search(10, long_query) + [
            {"frame": 20, "op": "hover", "target": "node-search-clear"}], scale=scale)
        assert result["nodeTree"]["query"] == long_query
        assert result["controls"]["node-search"][3] <= result["controls"]["inspector-toggle"][1]
        cleared = run(f"narrow_clear_{scale}", narrow + search(10, long_query) + hover_click(23, "node-search-clear"), scale=scale)
        assert cleared["nodeTree"]["query"] == "" and rows(cleared) == rows(baseline)

        # 搜索期间选中深层节点：清空后展开两层祖先，且等待完整树布局后把末尾节点滚入视口。
        data, (_, _, last) = long_tree_fixture(nested=True)
        collapsed = hover_click(7, "node-arrow:2") + hover_click(12, "node-arrow:1")
        selected = collapsed + search(18, "Row 74") + hover_click(28, f"node:{last}", x=0.01)
        for method, clear in (("cross", hover_click(36, "node-search-clear")),
                              ("keyboard", ui.clear_text(36, "node-search"))):
            revealed = run(f"clear_reveal_{method}_{scale}", selected + [
                {"frame": 32, "op": "tree-scroll", "x": 70, "y": 0}] + clear, data=data, scale=scale)
            assert_visible(revealed, last)
            assert revealed["nodeTree"]["query"] == ""
            assert revealed["nodeTree"]["open"]["1"] and revealed["nodeTree"]["open"]["2"]
            assert revealed["nodeTree"]["scroll"][0] == 70 and revealed["nodeTree"]["scroll"][1] > 0
            assert revealed["nodeTree"]["selectedNodes"] == [last]
        # 定位完成后可以自由滚动，不能每帧拉回选中行。
        manual = run(f"clear_reveal_manual_scroll_{scale}", selected + hover_click(36, "node-search-clear") + [
            {"frame": 48, "op": "tree-scroll", "x": 0, "y": 0}], data=data, scale=scale)
        assert manual["selected"] == last and manual["nodeTree"]["scroll"][1] == 0

    filtered = search(8, "target")
    selected = run("keyboard_selection", filtered + choose(18, 14) + key(24, "down"))
    assert selected["selected"] == 16
    selected = run("range_selection", filtered + choose(18, 14) + choose(26, 16, "shift"))
    assert selected["nodeTree"]["selectedNodes"] == [14, 16]
    multi_revealed = run("clear_reveal_multiselect", filtered + choose(18, 16) + choose(26, 14, "ctrl") + hover_click(34, "node-search-clear"))
    assert_visible(multi_revealed, 14)
    assert multi_revealed["nodeTree"]["open"]["6"] and multi_revealed["nodeTree"]["selectedNodes"] == [14, 16]
    no_selection = run("clear_without_selection", filtered + choose(18, 14) + choose(26, 14, "ctrl") + hover_click(34, "node-search-clear"))
    assert no_selection["selected"] == -1 and rows(no_selection) == [1, 6, 8, 16]
    assert no_selection["nodeTree"]["ensureVisibleFrames"] == 0 and not no_selection["nodeTree"]["open"]["6"]
    guarded = run("typing_shortcuts", filtered + key(18, "down") + key(22, "f2") + key(26, "ctrl+d") + key(30, "enter"))
    assert guarded["selected"] == 8 and not guarded["inspector"]
    restored = run("expanded_restored", hover_click(7, "node-arrow:6") + search(12, "target") + hover_click(24, "node-search-clear"))
    assert rows(restored) == [1, 6, 14, 8, 16] and restored["nodeTree"]["open"]["6"]
    inactive_data = fixture()
    inactive_data[6]["_active"] = False
    inactive = run("inactive_nodes", filtered, data=inactive_data)
    assert rows(inactive) == [14, 16]
    family = fixture()
    family[6]["_name"] = "TargetParent"
    matched_family = run("matching_parent_and_child", filtered, data=family)
    assert rows(matched_family) == [6, 14, 16]
    assert matched_family["controls"]["node:6"][0] == matched_family["controls"]["node:14"][0]
    hidden = run("hidden_nodes", filtered + hover_click(19, "visibility:14"))
    assert rows(hidden) == [14, 16]
    opened = run("properties", filtered + hover_click(18, "inspector-toggle") + choose(24, 14))
    assert opened["selected"] == 14 and opened["inspectorDocked"] and "14:/_name" in opened["controls"]

    rename = filtered + ui.tree_rename(18, "node:14", "Renamed")
    renamed = run("rename_refresh", rename, changed=True)
    assert rows(renamed) == [16]
    undone = run("rename_undo", rename + key(33, "ctrl+z"))
    assert rows(undone) == [14, 16]
    redone = run("rename_redo", rename + key(33, "ctrl+z") + key(39, "ctrl+y"), changed=True)
    assert rows(redone) == [16]
    deleted = run("delete_refresh", filtered + choose(18, 14) + key(24, "del"), changed=True)
    assert rows(deleted) == [16]
    duplicated = run("duplicate_refresh", filtered + choose(18, 16) + key(24, "ctrl+d"), changed=True)
    assert len(rows(duplicated)) == 3 and duplicated["document"][rows(duplicated)[-1]]["_name"] == "目标TARGET"
    moved = run("drag_filtered", filtered + drag(20, 14, 16), changed=True)
    assert moved["document"][14]["_parent"] == ui.ref(16) and rows(moved) == [16, 14]

    tabs = filtered + [{"frame": 18, "op": "new-tab", "path": str(other)}] + search(24, "branch")
    per_tab = run("tab_isolation", tabs + [{"frame": 36, "op": "activate-tab", "tab": 1}])
    assert per_tab["nodeTree"]["query"] == "target" and rows(per_tab) == [14, 16]
    assert per_tab["workspaces"][1]["node_tree"]["query"] == "branch"
    switched = run("document_switch", filtered + [{"frame": 20, "op": "open", "path": str(other)}])
    assert switched["nodeTree"]["query"] == ""
    # 清空预制搜索不能清掉节点搜索，两处 × 使用相同的命中尺寸。
    both_actions = filtered + [{"frame": 17, "op": "hover", "target": "search-query"}] + ui.text_edit(18, "search-query", "Working", enter=False)
    both = run("both_search_fields", both_actions)
    a, b = both["controls"]["search-clear"], both["controls"]["node-search-clear"]
    assert a[2] - a[0] == b[2] - b[0] and a[3] - a[1] == b[3] - b[1]
    prefab_cleared = run("prefab_search_clear", both_actions + hover_click(30, "search-clear"))
    assert "search-clear" not in prefab_cleared["controls"] and prefab_cleared["nodeTree"]["query"] == "target"
    # 画布仍可选中被搜索过滤的节点，不自动清空搜索或向结果插入父节点。
    canvas_data = fixture()
    canvas_data[8]["_trs"]["array"][0] = 500
    canvas_base = run("canvas_baseline", filtered, data=canvas_data)
    canvas_selected = run("canvas_unmatched", filtered + choose(18, 14) + preview_click(canvas_base, 8, 28), data=canvas_data)
    assert canvas_selected["selected"] == 8 and rows(canvas_selected) == [14, 16]
    assert canvas_selected["nodeTree"]["query"] == "target" and canvas_selected["nodeTree"]["ensureVisibleFrames"] == 0
    print("All node search GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
