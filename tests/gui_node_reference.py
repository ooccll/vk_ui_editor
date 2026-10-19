"""Real ImGui copy, release selection and tree-to-reference drag regression."""
import argparse
import copy
import json
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_workspace_tabs import key


TARGET = "13:/_N$target"
COMPONENT = "14:/_N$barSprite"


def fixture():
    data = ui.fixture()
    data[1]["_components"] = [ui.ref(13), ui.ref(14)]
    data[6]["_name"] = "Source"
    data[6]["_active"] = True
    data[6]["_components"] = [ui.ref(15), ui.ref(16)]
    data[8]["_components"].append(ui.ref(17))
    data += [{"__type__": "cc.Button", "node": ui.ref(1), "_enabled": True,
              "_N$target": ui.ref(8), "_N$transition": 0, "_N$interactable": True},
             {"__type__": "cc.ProgressBar", "node": ui.ref(1), "_enabled": True,
              "_N$barSprite": None, "_N$mode": 0, "_N$totalLength": 1, "_N$progress": 1}]
    for owner in (6, 6, 8):
        sprite = copy.deepcopy(data[12])
        sprite["node"] = ui.ref(owner)
        sprite["_spriteFrame"] = None
        data.append(sprite)
    return data


def drag(frame, source, target):
    return [{"frame": frame - 1, "op": "hover", "target": "node:" + str(source)},
            {"frame": frame, "op": "click", "target": "node:" + str(source)},
            {"frame": frame + 1, "op": "tree-checkpoint"}] + [
        {"frame": frame + offset, "op": "hover", "target": target} for offset in range(2, 6)] + [
        {"frame": frame + 6, "op": "tree-checkpoint"},
        {"frame": frame + 7, "op": "release", "target": target}]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--skip-system-clipboard", action="store_true",
                        help="Skip only OS text clipboard assertions when Windows denies clipboard access")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_node_reference"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    data = fixture()

    def run(name, actions=(), source_data=None, owner=1, scroll=0, scale=1, frames=76):
        prefix = hover_click(3, "back") + hover_click(8, "inspector-toggle")
        if owner == 1:
            prefix += [{"frame": 12, "op": "inspect", "id": 1}]
        prefix += [{"frame": 16, "op": "scroll", "y": scroll}]
        report, before, after = ui.run(args.exe, name, prefix + list(actions), inspect=8,
            scale=scale, frames=frames, data=data if source_data is None else source_data)
        if not any(a["op"] == "save" for a in actions):
            assert before == after, name
        return report

    def stable(report, primary=1, ids=None):
        assert report["selected"] == primary and report["nodeTree"]["selectedNodes"] == (ids or [primary]), report["nodeTree"]
        for event in report["events"]:
            if event["op"] == "tree-checkpoint":
                assert event["tree"]["selected"] == primary and event["tree"]["selectedNodes"] == (ids or [primary]), event

    def field_scroll(layout, field):
        bounds = layout["controls"]["inspector-content"]
        return max(0, layout["controls"][field][1] - bounds[1] - (bounds[3] - bounds[1]) * 0.4)

    def cursor_checkpoint(report, mode="grab", scale=1):
        states = [e["tree"] for e in report["events"] if e["op"] == "tree-checkpoint" and e["tree"]["dragActive"]]
        assert states, report["events"]
        state = states[-1]
        assert state["dragCursor"] == mode and state["dragCursorApplied"], state
        assert state["grabCursorLoaded"] and state["dragCursorSize"] == round(32 * scale), state

    def tooltip(name, source_data, expected, full_path, field=TARGET, owner=1, scale=1, scroll=None):
        layout = run(name + "_layout", source_data=source_data, owner=owner, scale=scale)
        report = run(name, [{"frame": 24, "op": "hover", "target": field}], source_data=source_data,
                     owner=owner, scale=scale, scroll=field_scroll(layout, field) if scroll is None else scroll)
        assert report["propertyLabels"][field + ":value"] == expected, report["propertyLabels"]
        assert report["propertyLabels"][field + ":tooltip"].split("\n")[0] == full_path
        assert "property-tooltip" in report["controls"]
        assert report["document"] == source_data and not report["dirty"]
        return report

    for scale in (1, 1.5, 2):
        layout = run(f"layout_{scale}", scale=scale)
        scroll = field_scroll(layout, TARGET)
        copied = run(f"copy_{scale}", ui.copy_text(24, TARGET), scroll=scroll, scale=scale)
        if not args.skip_system_clipboard:
            assert copied["clipboard"] == "Secondary"
        assert copied["propertyLabels"][TARGET + ":value"] == "Secondary"
        assert not copied["picker"]["open"] and not copied["dirty"]
        value, choose = copied["controls"][TARGET], copied["controls"][TARGET + ":choose"]
        assert value[2] < choose[0] and abs(value[1] - choose[1]) < 1
        readonly = run(f"readonly_{scale}", ui.text_edit(24, TARGET, "Changed", enter=False), scroll=scroll, scale=scale)
        assert readonly["document"] == data and not readonly["dirty"]
        dropped = run(f"drop_node_{scale}", drag(24, 6, TARGET), scroll=scroll, scale=scale)
        stable(dropped)
        expected = copy.deepcopy(data); expected[13]["_N$target"] = ui.ref(6)
        assert dropped["document"] == expected and dropped["dirty"]
        assert not dropped["nodeTree"]["dragActive"]
        assert dropped["nodeTree"]["dragCursor"] == "default"
        assert dropped["propertyLabels"][TARGET + ":value"] == "Source"
        cursor_checkpoint(dropped, scale=scale)
        tooltip(f"node_tip_{scale}", data, "Secondary", "Root\\Secondary", scale=scale)

    layout = run("layout")
    target_scroll, component_scroll = field_scroll(layout, TARGET), field_scroll(layout, COMPONENT)
    root = run("drop_root", drag(24, 1, TARGET), scroll=target_scroll)
    stable(root)
    assert root["document"][13]["_N$target"] == ui.ref(1)
    long_name = copy.deepcopy(data)
    long_name[8]["_name"] = "中文节点" + "图" * 180
    long_copy = run("long_text_copy", ui.copy_text(24, TARGET), source_data=long_name, scroll=target_scroll)
    if not args.skip_system_clipboard:
        assert long_copy["clipboard"] == long_name[8]["_name"]
    assert not long_copy["dirty"]
    tooltip("long_node_tip", long_name, long_name[8]["_name"], "Root\\" + long_name[8]["_name"])
    for name in ("关闭按钮", "A/B\\C", ""):
        named = copy.deepcopy(data)
        named[8]["_name"] = name
        tooltip("name_" + str(len(name)), named, name, "Root\\" + name.replace("/", "\\"))
    nested = copy.deepcopy(data)
    nested[1]["_children"] = [ui.ref(6)]
    nested[6]["_children"] = [ui.ref(8)]
    nested[8]["_parent"] = ui.ref(6)
    nested[6]["_name"] = nested[8]["_name"] = "同名"
    tooltip("same_name_tip", nested, "同名", "Root\\同名\\同名")
    for name, reference, display in (("none", None, "None"), ("missing", ui.ref(9999), '{"__id__":9999}')):
        unresolved = copy.deepcopy(data)
        unresolved[13]["_N$target"] = reference
        tooltip(name + "_tip", unresolved, display, display)
    multi = [{"frame": 22, "op": "key", "key": "ctrl", "down": True}] + hover_click(24, "node:6") + [
        {"frame": 27, "op": "key", "key": "ctrl", "down": False},
        {"frame": 29, "op": "key", "key": "shift", "down": True}] + hover_click(31, "node:1") + [
        {"frame": 34, "op": "key", "key": "shift", "down": False}, {"frame": 38, "op": "scroll", "y": target_scroll}]
    batch = run("drop_from_multi", multi + drag(44, 6, TARGET))
    stable(batch, ids=[1, 6])
    assert batch["document"][13]["_N$target"] == ui.ref(6)
    cursor_checkpoint(batch)
    assert batch["nodeTree"]["dragCursor"] == "default"
    selected = run("choose_popup", hover_click(24, TARGET + ":choose") +
                   hover_click(30, "node-choice:6") + hover_click(36, "reference-confirm"), scroll=target_scroll)
    assert selected["document"][13]["_N$target"] == ui.ref(6) and not selected["picker"]["open"]
    search = run("choose_search_reset", hover_click(24, TARGET + ":choose") +
                 ui.text_edit(30, "reference-search", "Source", enter=False) + hover_click(40, "reference-close") +
                 hover_click(46, TARGET + ":choose"), scroll=target_scroll)
    # 重开弹窗不再恢复上次搜索；历史词改从搜索框右侧的下拉框取回。
    assert search["picker"]["open"] and search["picker"]["search"] == ""
    assert "node-choice:6" in search["controls"]
    history = run("choose_search_history", hover_click(24, TARGET + ":choose") +
                  ui.text_edit(30, "reference-search", "Source", enter=False) + hover_click(40, "reference-close") +
                  hover_click(46, TARGET + ":choose") + hover_click(52, "reference-search-history") +
                  hover_click(60, "reference-search-history:0"), scroll=target_scroll, frames=100)
    assert history["picker"]["open"] and history["picker"]["search"] == "Source"
    assert "node-choice:6" in history["controls"]

    unique = run("component_unique", drag(24, 8, COMPONENT), scroll=component_scroll)
    stable(unique)
    assert unique["document"][14]["_N$barSprite"] == ui.ref(17)
    tooltip("component_tip", unique["document"], "cc.Sprite (Root\\Secondary)",
            "cc.Sprite (Root\\Secondary)", field=COMPONENT)
    multiple = drag(24, 6, COMPONENT)
    pending = run("component_candidates", multiple, scroll=component_scroll)
    stable(pending)
    assert pending["document"] == data and not pending["dirty"]
    assert all("reference-drop-component:" + str(i) in pending["controls"] for i in (15, 16))
    chosen = run("component_choose", multiple + hover_click(42, "reference-drop-component:16") +
                 hover_click(48, "reference-drop-confirm"), scroll=component_scroll)
    stable(chosen)
    assert chosen["document"][14]["_N$barSprite"] == ui.ref(16)
    canceled = run("component_cancel", multiple + hover_click(42, "reference-drop-cancel"), scroll=component_scroll)
    stable(canceled)
    assert canceled["document"] == data and not canceled["dirty"]
    no_match = run("component_no_match", drag(24, 1, COMPONENT), scroll=component_scroll)
    stable(no_match)
    assert no_match["document"] == data and "cc.Sprite" in no_match["error"]
    cursor_checkpoint(no_match, "not-allowed")
    assert no_match["nodeTree"]["dragCursor"] == "default"

    dropped = drag(24, 6, TARGET)
    undo = run("drop_undo", dropped + [{"frame": 40, "op": "undo"}], scroll=target_scroll)
    stable(undo)
    assert undo["document"] == data and not undo["dirty"] and undo["canRedo"]
    redo = run("drop_redo", dropped + [{"frame": 40, "op": "undo"}, {"frame": 46, "op": "redo"}], scroll=target_scroll)
    stable(redo)
    assert redo["document"][13]["_N$target"] == ui.ref(6)
    saved = run("drop_save", dropped + [{"frame": 40, "op": "save"}], scroll=target_scroll)
    assert not saved["dirty"] and json.loads((ui.PREFABS / "Working.prefab").read_text(encoding="utf-8")) == saved["document"]
    escape = [a for a in dropped if a["op"] != "release"] + key(30, "escape") + [{"frame": 35, "op": "release", "target": TARGET}]
    aborted = run("drop_escape", escape, scroll=target_scroll)
    stable(aborted)
    assert aborted["document"] == data and not aborted["nodeTree"]["dragActive"]
    assert aborted["nodeTree"]["dragCursor"] == "default"
    focus_lost = run("drop_focus_lost", [a for a in dropped if a["frame"] < 30] + [
        {"frame": 30, "op": "focus-event", "focused": False},
        {"frame": 34, "op": "tree-checkpoint"}], scroll=target_scroll)
    assert focus_lost["document"] == data and not focus_lost["nodeTree"]["dragActive"]
    assert focus_lost["nodeTree"]["dragCursor"] == "default"
    cross_page = [a for a in dropped if a["frame"] < 29] + [{"frame": 29, "op": "new-tab",
                  "path": str(ui.PREFABS / "Working.prefab")}, {"frame": 34, "op": "release", "target": "node-panel"}]
    pages = run("drop_page_changed", cross_page, scroll=target_scroll)
    assert all(page["document"] == data for page in pages["workspaces"])
    assert pages["nodeTree"]["dragCursor"] == "default"

    widget = ui.widget_fixture()
    widget_layout = run("widget_layout", source_data=widget, owner=8)
    scroll = field_scroll(widget_layout, "3:/_target")
    for source, valid in ((1, True), (6, True), (8, False)):
        report = run("widget_drop_" + str(source), drag(24, source, "3:/_target"), source_data=widget, owner=8, scroll=scroll)
        stable(report, 8)
        assert report["document"][3]["_target"] == (ui.ref(source) if valid else None)
        if not valid:
            assert "Widget Target" in report["error"] and not report["dirty"]
    widget[3]["_target"] = ui.ref(6)
    tooltip("widget_target_tip", widget, "Hidden", "Root\\Hidden", field="3:/_target", owner=8)
    widget[3]["_target"] = ui.ref(8)
    tooltip("widget_invalid_tip", widget, '无法解析的引用：{"__id__":8}',
            '无法解析的引用：{"__id__":8}', field="3:/_target", owner=8)

    # Inspect state between press and release, and cancel a held click with Escape.
    press = [{"frame": 23, "op": "hover", "target": "node:6"},
             {"frame": 24, "op": "click", "target": "node:6"},
             {"frame": 26, "op": "tree-checkpoint"}]
    released = run("select_on_release", press + [{"frame": 28, "op": "release", "target": "node:6"},
                                                 {"frame": 30, "op": "tree-checkpoint"}])
    points = [e["tree"] for e in released["events"] if e["op"] == "tree-checkpoint"]
    assert [p["selected"] for p in points] == [1, 6]
    modifiers = run("modifiers_captured_on_press", [{"frame": 22, "op": "key", "key": "ctrl", "down": True}] + press +
                    [{"frame": 27, "op": "key", "key": "ctrl", "down": False},
                     {"frame": 28, "op": "release", "target": "node:6"}])
    assert modifiers["nodeTree"]["selectedNodes"] == [1, 6] and modifiers["selected"] == 6
    click_cancel = run("click_escape", press + key(27, "escape") + [{"frame": 31, "op": "release", "target": "node:6"}])
    stable(click_cancel)
    if args.skip_system_clipboard:
        print("SKIP OS text clipboard assertions (explicit flag); copy inputs and read-only state remain exercised.", flush=True)
    print("All node reference and release selection GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
