"""Exercise compact Lua arrays/constants with real ImGui inputs and isolated prefabs."""
import argparse
import copy
import json
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click as click
from gui_node_reference import drag


def fixture():
    data = ui.fixture()
    data[1]["_components"] = [ui.ref(4)]
    data[4]["variablesTable"] = [ui.ref(13), ui.ref(15)]
    data[4]["constVariables"] = [ui.ref(17)]
    data += [
        {"__type__": "cc.LuaVariableTable", "tableName": "First", "luaVariableTable": [ui.ref(14)]},
        {"__type__": "cc.LuaVariable", "name": "MemberA", "_node": ui.ref(8), "type": 2},
        {"__type__": "cc.LuaVariableTable", "tableName": "Second", "luaVariableTable": [ui.ref(16)]},
        {"__type__": "cc.LuaVariable", "name": "MemberB", "_node": ui.ref(6), "type": 3},
        {"__type__": "cc.LuaConstVariable", "name": "Limit", "value": "0010"},
    ]
    return data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_lua_bindings"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    data = fixture()

    def run(name, actions=(), source=None, scale=1, width=360, docked=False, frames=52):
        setup = ([{"frame": 1, "op": "panel", "width": width * scale}] + click(3, "1:section"))
        if docked:
            setup = (click(3, "back") + click(8, "inspector-toggle") +
                     [{"frame": 12, "op": "inspect", "id": 1}] + click(16, "1:section"))
        result, before, after = ui.run(args.exe, name, setup + list(actions),
            data=data if source is None else source, inspect=8 if docked else 1, scale=scale, frames=frames)
        if not any(a["op"] == "save" for a in actions):
            assert before == after, name
        return result

    def clean(report, source=data, undoable=False):
        assert report["document"] == source and not report["dirty"] and report["canUndo"] == undoable

    def row(report, keys, scale):
        controls = report["controls"]
        boxes = [controls[k] for k in keys]
        centers = [(b[1] + b[3]) / 2 for b in boxes]
        assert max(centers) - min(centers) <= scale, (keys, boxes)
        assert all(a[2] <= b[0] for a, b in zip(boxes, boxes[1:])), (keys, boxes)
        bounds = controls["node-panel"]
        assert all(bounds[0] <= b[0] < b[2] <= bounds[2] for b in boxes), (bounds, keys, boxes)

    def footer(report, prefix, count, previous, following=None, scale=1):
        controls = report["controls"]
        row(report, [prefix + ":add", prefix + ":count"], scale)
        count_box, add_box = (controls[prefix + suffix] for suffix in (":count", ":add"))
        assert controls[previous][3] <= count_box[1], (prefix, controls[previous], count_box)
        if following:
            assert max(count_box[3], add_box[3]) <= controls[following][1], (prefix, following)
        assert abs(add_box[0] - controls[prefix + "/0:remove"][0]) <= scale
        assert report["propertyLabels"][prefix + ":count"] == str(count)

    for scale in (1, 1.5, 2):
        for width in (360, 200):
            source = copy.deepcopy(data)
            source[13]["tableName"] = "超长数组名" * 40
            source[17]["value"] = "很长的常量文本" * 40
            report = run(f"layout_{width}_{scale}", source=source, scale=scale, width=width)
            clean(report, source)
            for owner, path, obj, value in ((4, "variables", 10, "_node"),
                (13, "luaVariableTable", 14, "_node"), (15, "luaVariableTable", 16, "_node"),
                (4, "constVariables", 17, "value")):
                prefix = f"{owner}:/{path}"
                member = path == "luaVariableTable"
                keys = [prefix + "/0:remove", prefix + "/0:label"]
                if not member:
                    keys.append(f"{obj}:/name")
                keys.append(f"{obj}:/{value}")
                if value == "_node":
                    keys.append(f"{obj}:/_node:choose")
                row(report, keys, scale)
                assert prefix + "/0:expand" not in report["controls"]
                headers = [(":node-header" if value == "_node" else ":value-header", value)]
                if member:
                    assert f"{obj}:/name" not in report["controls"]
                    assert prefix + ":name-header" not in report["controls"]
                    node_box = report["controls"][f"{obj}:/_node"]
                    ordinary = report["controls"]["10:/_node"]
                    assert node_box[0] < ordinary[0] and node_box[2] - node_box[0] > ordinary[2] - ordinary[0]
                    assert abs(report["controls"][f"{obj}:/_node:choose"][2] -
                               report["controls"]["10:/_node:choose"][2]) <= scale
                else:
                    headers.append((":name-header", "name"))
                for suffix, field in headers:
                    a, b = (report["controls"][k] for k in (prefix + suffix, f"{obj}:/{field}"))
                    assert abs(a[0] - b[0]) <= scale and a[3] <= b[1]
            for index, obj in ((0, 13), (1, 15)):
                prefix = f"4:/variablesTable/{index}"
                row(report, [prefix + ":remove", prefix + ":label", f"{obj}:/tableName"], scale)
                controls = report["controls"]
                assert controls[f"{obj}:/luaVariableTable/0:remove"][0] >= controls[prefix + ":remove"][0] + 16 * scale
                assert controls[prefix + ":remove"][0] == controls["4:/constVariables/0:remove"][0]
            assert "14:/type" not in report["controls"] and "16:/type" not in report["controls"]
            assert "4:/variablesTable:value-header" not in report["controls"]
            for prefix, count, previous, following in (
                ("4:/variables", 1, "10:/_node", "4:/variablesTable:label"),
                ("13:/luaVariableTable", 1, "14:/_node", "15:/tableName"),
                ("15:/luaVariableTable", 1, "16:/_node", "4:/variablesTable:count"),
                ("4:/variablesTable", 2, "15:/luaVariableTable:add", "4:/constVariables:label"),
                ("4:/constVariables", 1, "17:/value", "4:/animNode:label"),
            ):
                footer(report, prefix, count, previous, following, scale)

            empty_source = copy.deepcopy(data)
            empty_source[4].update(variables=[], variablesTable=[], constVariables=[])
            empty_report = run(f"empty_layout_{width}_{scale}", source=empty_source, scale=scale, width=width)
            clean(empty_report, empty_source)
            for path in ("variables", "variablesTable", "constVariables"):
                prefix = f"4:/{path}"
                row(empty_report, [prefix + ":add", prefix + ":count"], scale)
                assert abs(empty_report["controls"][prefix + ":add"][0] -
                           report["controls"][prefix + "/0:remove"][0]) <= scale
                assert empty_report["propertyLabels"][prefix + ":count"] == "0"

            empty_source = copy.deepcopy(data)
            empty_source[13]["luaVariableTable"] = []
            empty_report = run(f"empty_members_{width}_{scale}", source=empty_source, scale=scale, width=width)
            clean(empty_report, empty_source)
            prefix = "13:/luaVariableTable"
            row(empty_report, [prefix + ":add", prefix + ":count"], scale)
            assert abs(empty_report["controls"][prefix + ":add"][0] -
                       report["controls"][prefix + "/0:remove"][0]) <= scale
            assert empty_report["propertyLabels"][prefix + ":count"] == "0"

    collapsed = run("collapse_group", click(10, "4:/variablesTable/0:expand"))
    clean(collapsed)
    assert "14:/_node" not in collapsed["controls"] and "16:/_node" in collapsed["controls"]
    assert "13:/tableName" in collapsed["controls"]
    assert "13:/luaVariableTable:add" not in collapsed["controls"] and "13:/luaVariableTable:count" not in collapsed["controls"]
    footer(collapsed, "15:/luaVariableTable", 1, "16:/_node", "4:/variablesTable:count")
    reopened = run("reopen_group", click(10, "4:/variablesTable/0:expand") + click(16, "4:/variablesTable/0:expand"))
    clean(reopened)
    assert "14:/_node" in reopened["controls"]
    collapsed_lists = run("collapse_lists", click(10, "4:/variablesTable:expand") + click(16, "4:/constVariables:expand"))
    clean(collapsed_lists)
    assert "13:/tableName" not in collapsed_lists["controls"] and "17:/name" not in collapsed_lists["controls"]
    assert all(prefix + suffix not in collapsed_lists["controls"]
               for prefix in ("4:/variablesTable", "4:/constVariables", "13:/luaVariableTable", "15:/luaVariableTable")
               for suffix in (":add", ":count"))

    edits = ui.text_edit(10, "13:/tableName", "新数组") + ui.text_edit(22, "17:/name", "常量") + ui.text_edit(34, "17:/value", "007.5")
    edited = run("inline_edit", edits)
    expected = copy.deepcopy(data)
    expected[13]["tableName"] = "新数组"
    expected[17].update(name="常量", value="007.5")
    assert edited["document"] == expected and edited["dirty"] and "14:/_node" in edited["controls"]
    clean(run("edit_undo", edits + [{"frame": f, "op": "undo"} for f in (44, 48, 52)], frames=60))
    redone = run("edit_redo", edits + [{"frame": 44, "op": "undo"}, {"frame": 48, "op": "redo"}])
    assert redone["document"] == expected
    saved = run("save", edits + [{"frame": 44, "op": "save"}])
    stored = json.loads((ui.PREFABS / "Working.prefab").read_text(encoding="utf-8"))
    assert stored == expected == saved["document"] and not saved["dirty"]
    clean(run("reload", source=stored), stored)

    choose = click(10, "14:/_node:choose") + click(16, "node-choice:6")
    clean(run("choose_cancel", choose + click(22, "reference-close")))
    choose += click(22, "reference-confirm")
    selected = run("choose_member", choose)
    expected = copy.deepcopy(data)
    expected[14]["_node"] = ui.ref(6)
    assert selected["document"] == expected
    clean(run("choose_undo", choose + [{"frame": 30, "op": "undo"}]))
    redone = run("choose_redo", choose + [{"frame": 30, "op": "undo"}, {"frame": 34, "op": "redo"}])
    assert redone["document"] == expected
    same = click(10, "14:/_node:choose") + click(16, "node-choice:8") + click(22, "reference-confirm")
    clean(run("choose_same_member", same))
    for scale in (1.5, 2):
        narrow = run(f"choose_member_narrow_{scale}", choose, scale=scale, width=200)
        assert narrow["document"] == expected
    dropped = run("drop_member", drag(24, 6, "14:/_node"), docked=True)
    assert dropped["document"] == expected and dropped["selected"] == 1
    clean(run("drop_undo", drag(24, 6, "14:/_node") + [{"frame": 38, "op": "undo"}], docked=True))
    revealed = run("reveal_member", click(24, "14:/_node") + [{"frame": 30, "op": "tree-checkpoint"}], docked=True)
    clean(revealed)
    state = next(e["tree"] for e in revealed["events"] if e["op"] == "tree-checkpoint")
    assert state["referenceReveal"]["node"] == 8 and state["referenceReveal"]["alpha"] > 0 and state["selected"] == 1

    fresh = copy.deepcopy(data)
    fresh[14].update(_node=None, name="")
    first_expected = copy.deepcopy(fresh)
    first_expected[14].update(_node=ui.ref(6), name="Hidden")
    first = run("first_member_choose", choose, source=fresh)
    assert first["document"] == first_expected
    clean(run("first_member_choose_undo", choose + [{"frame": 30, "op": "undo"}], source=fresh), fresh)
    first = run("first_member_choose_redo", choose + [{"frame": 30, "op": "undo"}, {"frame": 34, "op": "redo"}], source=fresh)
    assert first["document"] == first_expected
    first = run("first_member_drop", drag(24, 6, "14:/_node"), source=fresh, docked=True)
    assert first["document"] == first_expected
    clean(run("first_member_drop_undo", drag(24, 6, "14:/_node") + [{"frame": 38, "op": "undo"}],
              source=fresh, docked=True), fresh)
    rebound = choose + click(30, "14:/_node:choose") + click(36, "node-choice:8") + click(42, "reference-confirm")
    rebound_expected = copy.deepcopy(first_expected)
    rebound_expected[14]["_node"] = ui.ref(8)
    rebound_report = run("first_member_rebind_save", rebound + [{"frame": 48, "op": "save"}], source=fresh, frames=56)
    stored = json.loads((ui.PREFABS / "Working.prefab").read_text(encoding="utf-8"))
    assert rebound_report["document"] == stored == rebound_expected and not rebound_report["dirty"]
    clean(run("first_member_reload", source=stored), stored)

    legacy_empty = copy.deepcopy(data)
    legacy_empty[14]["name"] = ""
    clean(run("legacy_empty_save", [{"frame": 10, "op": "save"}], source=legacy_empty), legacy_empty)
    legacy_expected = copy.deepcopy(legacy_empty)
    legacy_expected[14]["_node"] = ui.ref(6)
    legacy = run("legacy_empty_rebind", choose, source=legacy_empty)
    assert legacy["document"] == legacy_expected and legacy["document"][14]["name"] == ""

    clear = click(10, "14:/_node:choose") + click(16, "reference-clear") + click(22, "reference-confirm")
    cleared_expected = copy.deepcopy(data)
    cleared_expected[14]["_node"] = None
    cleared = run("clear_member", clear)
    assert cleared["document"] == cleared_expected
    clean(run("clear_member_undo", clear + [{"frame": 30, "op": "undo"}]))
    rebind_after_clear = clear + click(30, "14:/_node:choose") + click(36, "node-choice:6") + click(42, "reference-confirm")
    assert run("rebind_cleared_member", rebind_after_clear)["document"] == expected
    ordinary = choose + click(30, "10:/_node:choose") + click(36, "node-choice:6") + click(42, "reference-confirm")
    ordinary_expected = copy.deepcopy(expected)
    ordinary_expected[10].update(_node=ui.ref(6), name="Hidden")
    assert run("member_then_variable", ordinary)["document"] == ordinary_expected

    for name, add, remove, owner, path, type_name in (
        ("member", "13:/luaVariableTable:add", "13:/luaVariableTable/1:remove", 13, "luaVariableTable", "cc.LuaVariable"),
        ("group", "4:/variablesTable:add", "4:/variablesTable/2:remove", 4, "variablesTable", "cc.LuaVariableTable"),
        ("constant", "4:/constVariables:add", "4:/constVariables/1:remove", 4, "constVariables", "cc.LuaConstVariable"),
    ):
        added = run("add_" + name, click(10, add))
        assert len(added["document"][owner][path]) == len(data[owner][path]) + 1
        assert added["document"][-1]["__type__"] == type_name
        assert added["propertyLabels"][f"{owner}:/{path}:count"] == str(len(data[owner][path]) + 1)
        clean(run("add_remove_" + name, click(10, add) + click(18, remove)), undoable=True)
        clean(run("add_undo_" + name, click(10, add) + [{"frame": 18, "op": "undo"}]))

    # Removing the first group must not transfer its name draft or collapse state to the second.
    remove = ui.text_edit(10, "13:/tableName", "Draft", enter=False) + click(20, "4:/variablesTable/0:remove")
    removed = run("delete_edited_group", remove + [{"frame": 28, "op": "save"}])
    assert removed["document"][4]["variablesTable"] == [ui.ref(15)]
    assert removed["document"][16] == data[16] and "14:/_node" not in removed["controls"]
    assert "16:/_node" in removed["controls"] and not removed["dirty"]
    clean(run("delete_group_undo", click(10, "4:/variablesTable/0:remove") + [{"frame": 18, "op": "undo"}]))
    shifted = run("delete_collapsed_group", click(10, "4:/variablesTable/0:expand") +
                  click(18, "4:/variablesTable/0:remove"))
    assert "16:/_node" in shifted["controls"] and "14:/_node" not in shifted["controls"]
    constant_deleted = run("delete_constant", click(10, "4:/constVariables/0:remove"))
    assert constant_deleted["document"][4]["constVariables"] == []

    empty = copy.deepcopy(data)
    empty[4].update(variables=[], variablesTable=[], constVariables=[])
    initial = run("empty", source=empty)
    clean(initial, empty)
    assert all("4:/" + p + ":add" in initial["controls"] for p in ("variables", "variablesTable", "constVariables"))
    for path in ("variables", "variablesTable", "constVariables"):
        assert initial["propertyLabels"][f"4:/{path}:count"] == "0"
        assert initial["controls"][f"4:/{path}:count"][1] > initial["controls"][f"4:/{path}:label"][3]
    populated = run("empty_create", click(10, "4:/variablesTable:add") + click(18, "18:/luaVariableTable:add") +
                    click(26, "4:/constVariables:add"), source=empty)
    assert populated["document"][18]["luaVariableTable"] == [ui.ref(19)]
    assert "19:/_node" in populated["controls"] and "19:/name" not in populated["controls"] and "20:/value" in populated["controls"]

    nullable = copy.deepcopy(data)
    nullable[4].update(variables=None, constVariables=None)
    nullable[13]["luaVariableTable"] = None
    clean(run("null_lists", source=nullable), nullable)
    populated = run("null_create", click(10, "4:/variables:add") + click(18, "13:/luaVariableTable:add") +
                    click(26, "4:/constVariables:add"), source=nullable)
    assert populated["document"][4]["variables"] == [ui.ref(18)]
    assert populated["document"][13]["luaVariableTable"] == [ui.ref(19)]
    assert populated["document"][4]["constVariables"] == [ui.ref(20)]

    many = copy.deepcopy(data)
    for index in range(1, 40):
        many[4]["variables"].append(ui.ref(len(many)))
        many.append({"__type__": "cc.LuaVariable", "name": f"Entry{index}", "_node": ui.ref(8), "type": 0})
    layout = run("long_list", source=many)
    clean(layout, many)
    controls = layout["controls"]
    viewport = controls["inspector-content"]
    assert controls["4:/variables:add"][1] > viewport[3]
    scroll = controls["4:/variables:add"][1] - viewport[1] - (viewport[3] - viewport[1]) * .6
    actions = [{"frame": 8, "op": "scroll", "y": scroll}]
    actions += click(12, "4:/variables:add") + click(20, "4:/variables:add")
    added = run("long_list_add_twice", actions, source=many)
    assert len(added["document"][4]["variables"]) == 42 and added["propertyLabels"]["4:/variables:count"] == "42"
    bounds, button = added["controls"]["inspector-content"], added["controls"]["4:/variables:add"]
    assert bounds[1] <= button[1] < button[3] <= bounds[3]
    restored = run("long_list_add_remove", actions + click(28, "4:/variables/41:remove") +
                   click(36, "4:/variables/40:remove"), source=many)
    clean(restored, many, undoable=True)

    invalid = copy.deepcopy(data)
    invalid[13]["luaVariableTable"] = [ui.ref(9999)]
    invalid[4]["constVariables"] = [ui.ref(9998)]
    report = run("invalid_references", source=invalid)
    clean(report, invalid)
    for prefix in ("13:/luaVariableTable", "4:/constVariables"):
        assert report["controls"][prefix + ":add"][0] == report["controls"][prefix + "/0:remove"][0]
    fixed = run("remove_invalid", click(10, "13:/luaVariableTable/0:remove") +
                click(18, "4:/constVariables/0:remove"), source=invalid)
    assert fixed["document"][13]["luaVariableTable"] == [] and fixed["document"][4]["constVariables"] == []
    print("PASS Lua array/constant layout, editing, references, history and persistence")


if __name__ == "__main__":
    main()
