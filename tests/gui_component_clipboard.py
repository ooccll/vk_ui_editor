"""Real ImGui interactions for component snapshots, paste selection and deletion."""
import argparse
import json
from pathlib import Path

import gui_inspector_edit as ui
from gui_add_component import key


def fixture():
    data = ui.fixture()
    data[1]["_components"] = [ui.ref(2), ui.ref(3), ui.ref(4)]
    data[6]["_active"] = True
    data[12] = None
    data[2]["_enabled"] = False
    data[2]["unknownData"] = {"self": ui.ref(2), "owner": ui.ref(1), "peer": ui.ref(4), "external": ui.ref(8)}
    data[3]["_alignFlags"] = 8
    return data


def click(frame, target, button=0):
    return [{"frame": frame - 1, "op": "hover", "target": target},
            {"frame": frame, "op": "click", "target": target, "button": button},
            {"frame": frame + 1, "op": "release", "target": target, "button": button}]


def compact(start=2):
    return sum((click(start + i * 4, f"{component}:section") for i, component in enumerate((1, 2, 3, 4))), [])


def copies(start=18):
    return sum((click(start + i * 4, f"{component}:component-copy") for i, component in enumerate((2, 3, 4))), [])


def menu(frame):
    return [{"frame": frame - 3, "op": "scroll", "y": 100000}] + click(frame, "component-paste")


def choice(frame, entry):
    return click(frame, f"component-paste-choice:{entry}")


def components(report, node):
    return [report["document"][ref["__id__"]] for ref in report["document"][node]["_components"]]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_component_clipboard"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)

    def run(name, actions=(), data=None, frames=70, scale=1):
        return ui.run(args.exe, name, actions, data=fixture() if data is None else data, frames=frames, scale=scale)

    baseline, before, after = run("headers", compact(), frames=24)
    for component in (2, 3, 4):
        header = baseline["controls"][f"{component}:section"]
        copy_rect = baseline["controls"][f"{component}:component-copy"]
        delete_rect = baseline["controls"][f"{component}:component-delete"]
        enabled_rect = baseline["controls"][f"{component}:/_enabled"]
        assert header[0] < copy_rect[0] < copy_rect[2] <= delete_rect[0] < delete_rect[2] <= enabled_rect[0] < enabled_rect[2] <= header[2]
    assert "1:component-copy" not in baseline["controls"] and before == after
    left, right = baseline["controls"]["component-paste"], baseline["controls"]["component-add"]
    assert left[2] < right[0] and abs(left[1] - right[1]) < 1

    accumulated, before, after = run("copy_accumulates", compact() + copies(), frames=34)
    assert [e["type"] for e in accumulated["componentClipboard"]["entries"]] == ["cc.Label", "cc.Widget", "cc.LuaBind"]
    assert not accumulated["dirty"] and before == after
    updated, _, _ = run("recopy_updates", compact() + click(18, "2:component-copy") + [
        {"frame": 22, "op": "set", "id": 2, "path": "/_string", "value": "Newest"}] +
        click(26, "2:component-copy") + [{"frame": 30, "op": "inspect", "id": 6}] +
        click(34, "6:section") + menu(40) + choice(44, 1) + click(48, "component-paste-confirm"), frames=56)
    assert len(updated["componentClipboard"]["entries"]) == 1 and components(updated, 6)[0]["_string"] == "Newest"

    to_child = compact() + copies() + [{"frame": 30, "op": "inspect", "id": 6}] + click(34, "6:section") + menu(40)
    batch = to_child + choice(44, 1) + choice(48, 2) + choice(52, 3) + click(56, "component-paste-confirm")
    pasted, before, after = run("multi_paste", batch)
    assert [c["__type__"] for c in components(pasted, 6)] == ["cc.Label", "cc.Widget", "cc.LuaBind"]
    child_label, _, child_lua = components(pasted, 6)
    child_refs = pasted["document"][6]["_components"]
    assert child_label["unknownData"]["owner"] == ui.ref(6) and child_label["unknownData"]["peer"] == child_refs[2]
    assert child_label["unknownData"]["external"] == ui.ref(8) and not child_label["_enabled"]
    assert child_lua["variables"][0] != ui.ref(10) and pasted["dirty"] and before == after
    assert len(pasted["componentClipboard"]["entries"]) == 3 and "component-paste-choice:1" not in pasted["controls"]
    saved, before, after = run("paste_saved", batch + click(64, "save"), frames=74)
    assert before != after and not saved["dirty"] and len(json.loads(after)[6]["_components"]) == 3

    closed, before, after = run("cancel_paste", to_child + choice(44, 1) + click(48, "component-paste-cancel"), frames=56)
    assert not components(closed, 6) and not closed["dirty"] and before == after
    escaped, before, after = run("escape_paste", to_child + choice(44, 1) + key(48, "escape"), frames=56)
    assert not components(escaped, 6) and "component-paste-choice:1" not in escaped["controls"] and before == after
    cleared, before, after = run("clear_list", compact() + copies() + menu(32) + click(36, "component-clipboard-clear"), frames=44)
    assert not cleared["componentClipboard"]["entries"] and not cleared["dirty"] and before == after
    context, before, after = run("right_delete_entry", compact() + copies() + menu(32) +
        click(36, "component-paste-choice:2", 1) + click(40, "component-clipboard-delete:2"), frames=48)
    assert [e["id"] for e in context["componentClipboard"]["entries"]] == [1, 3] and before == after
    empty, before, after = run("empty_list", compact() + menu(20) + click(24, "component-paste-confirm"), frames=30)
    assert not empty["dirty"] and before == after and "component-clipboard-clear" in empty["controls"]
    changed, before, after = run("node_change_closes_list", compact() + copies() + menu(32) +
        [{"frame": 38, "op": "inspect", "id": 6}], frames=46)
    assert "component-paste-choice:1" not in changed["controls"] and len(changed["componentClipboard"]["entries"]) == 3 and before == after

    same_type = (compact() + click(18, "2:component-copy") + [{"frame": 22, "op": "inspect", "id": 8}] +
        click(26, "8:section") + click(30, "9:section") + click(34, "9:component-copy") + [
        {"frame": 38, "op": "inspect", "id": 6}] + click(42, "6:section") + menu(48) + choice(52, 1) + choice(56, 2))
    mutually_exclusive, before, after = run("same_type_selection", same_type, frames=62)
    assert [e["selected"] for e in mutually_exclusive["componentClipboard"]["entries"]] == [False, True] and before == after
    last_choice, _, _ = run("same_type_pasted", same_type + click(62, "component-paste-confirm"), frames=70)
    assert len(components(last_choice, 6)) == 1 and components(last_choice, 6)[0]["_string"] == "Secondary"

    other = ui.PREFABS / "Other.prefab"
    other_data = fixture()
    other_data[2]["_string"] = other_data[2]["_N$string"] = "Target"
    other_data[2]["_id"] = "destination-label"
    other.write_text(json.dumps(other_data), encoding="utf-8")
    other_before = other.read_bytes()
    across_tabs = (compact() + copies() + [{"frame": 30, "op": "new-tab", "path": str(other)},
        {"frame": 34, "op": "inspect", "id": 1}, {"frame": 36, "op": "close-tab", "tab": 1}] + compact(40) + menu(58) +
        choice(62, 1) + choice(66, 2) + choice(70, 3) + click(74, "component-paste-confirm"))
    cross, before, after = run("cross_prefab_after_source_closed", across_tabs, frames=84)
    assert len(cross["workspaces"]) == 1 and len(cross["componentClipboard"]["entries"]) == 3
    assert cross["document"][2]["_id"] == "destination-label" and cross["document"][2]["_string"] == "Original"
    assert cross["document"][2]["unknownData"]["external"] is None and cross["document"][2]["unknownData"]["peer"] == ui.ref(4)
    assert "引用" in cross["componentClipboard"]["message"] and other_before == other.read_bytes() and before == after

    deleted, before, after = run("delete_component", compact() + click(18, "3:component-delete"), frames=26)
    assert deleted["document"][3] is None and ui.ref(3) not in deleted["document"][1]["_components"] and before == after and deleted["dirty"]
    deletion_saved, before, after = run("delete_saved", compact() + click(18, "3:component-delete") + click(24, "save"), frames=32)
    assert json.loads(after)[3] is None and not deletion_saved["dirty"] and before != after
    cascadedata = fixture()
    cascadedata[1]["_components"] += [ui.ref(13), ui.ref(14)]
    cascadedata += [{"__type__": "cc.LabelOutline", "node": ui.ref(1), "_enabled": True, "_width": 2},
                   {"__type__": "cc.LabelShadow", "node": ui.ref(1), "_enabled": True}]
    delete_action = compact() + click(18, "2:component-delete")
    confirmation, before, after = run("cascade_confirmation", delete_action, data=cascadedata, frames=26)
    assert "component-delete-confirm" in confirmation["controls"] and not confirmation["dirty"] and before == after
    canceled, before, after = run("cascade_cancel", delete_action + click(26, "component-delete-cancel"), data=cascadedata, frames=34)
    assert canceled["document"][2] and canceled["document"][13] and canceled["document"][14] and not canceled["dirty"] and before == after
    cascade, before, after = run("cascade_delete", delete_action + click(26, "component-delete-confirm"), data=cascadedata, frames=34)
    assert all(cascade["document"][i] is None for i in (2, 13, 14)) and len(components(cascade, 1)) == 2 and before == after

    invalid_actions = ui.text_edit(2, "1:/_opacity", "999") + compact(14) + click(32, "2:component-copy")
    invalid, before, after = run("invalid_draft_blocks_copy", invalid_actions, frames=42)
    assert not invalid["componentClipboard"]["entries"] and invalid["error"] and before == after
    invalid_delete, before, after = run("invalid_draft_blocks_delete", ui.text_edit(2, "1:/_opacity", "999") +
        compact(14) + click(32, "3:component-delete"), frames=42)
    assert invalid_delete["document"][3] and invalid_delete["error"] and before == after
    invalid_paste_actions = (compact() + click(18, "2:component-copy") + [{"frame": 22, "op": "inspect", "id": 6}] +
        ui.text_edit(26, "6:/_opacity", "999") + click(36, "6:section") + menu(42) + choice(46, 1) + click(50, "component-paste-confirm"))
    invalid_paste, before, after = run("invalid_draft_blocks_paste", invalid_paste_actions, frames=58)
    assert not components(invalid_paste, 6) and invalid_paste["error"] and before == after and "component-paste-choice:1" in invalid_paste["controls"]

    conflict_data = fixture()
    conflict_data[9] = ui.fixture()[12]
    conflict_data[9]["node"] = ui.ref(8)
    conflict_data[8]["_components"] = [ui.ref(13), ui.ref(9)]
    conflict_data += [{"__type__": "cc.SpriteExt", "node": ui.ref(8), "_enabled": True}]
    conflict_actions = (compact() + click(18, "3:component-copy") + [{"frame": 22, "op": "inspect", "id": 8}] +
        click(26, "8:section") + click(30, "13:section") + click(34, "9:section") + click(38, "9:component-copy") + [
        {"frame": 42, "op": "inspect", "id": 1}, {"frame": 44, "op": "set", "id": 3, "path": "/_alignFlags", "value": 0}] +
        menu(48) + choice(52, 1) + choice(56, 2) + click(60, "component-paste-confirm"))
    skipped, before, after = run("renderer_conflict_skipped", conflict_actions, data=conflict_data, frames=68)
    assert skipped["document"][3]["_alignFlags"] == 8 and len(skipped["document"]) == len(conflict_data)
    assert "冲突" in skipped["componentClipboard"]["message"] and before == after

    changed_confirmation, before, after = run("node_change_closes_delete", delete_action + [
        {"frame": 26, "op": "inspect", "id": 6}], data=cascadedata, frames=34)
    assert "component-delete-confirm" not in changed_confirmation["controls"] and not changed_confirmation["dirty"] and before == after

    shared_actions = compact() + click(18, "2:component-copy") + [{"frame": 22, "op": "new-tab", "path": str(ui.PREFABS / "Working.prefab")},
        {"frame": 26, "op": "inspect", "id": 1}] + compact(30) + click(46, "3:component-delete")
    shared, before, after = run("shared_document_delete", shared_actions, frames=54)
    assert len(shared["workspaces"]) == 2 and all(page["document"][3] is None for page in shared["workspaces"])
    assert len(shared["componentClipboard"]["entries"]) == 1 and before == after
    shared_draft_actions = (click(2, "1:section") + click(6, "2:section") + ui.text_edit(10, "3:/_left", "1.2.3px") + [
        {"frame": 20, "op": "new-tab", "path": str(ui.PREFABS / "Working.prefab")},
        {"frame": 24, "op": "inspect", "id": 1}] + compact(28) + click(44, "3:component-delete") + [
        {"frame": 48, "op": "activate-tab", "tab": 1}])
    removed_draft, before, after = run("shared_deleted_draft_cleared", shared_draft_actions, frames=58)
    assert removed_draft["document"][3] is None and not removed_draft["drafts"] and not removed_draft["error"] and before == after
    shared_picker_actions = (click(2, "1:section") + click(6, "2:section") + click(10, "3:/_target") + [
        {"frame": 16, "op": "new-tab", "path": str(ui.PREFABS / "Working.prefab")},
        {"frame": 20, "op": "inspect", "id": 1}] + compact(24) + click(40, "3:component-delete") + [
        {"frame": 48, "op": "activate-tab", "tab": 1}])
    removed_picker, before, after = run("shared_deleted_picker_closed", shared_picker_actions, frames=58)
    assert removed_picker["document"][3] is None and not removed_picker["picker"]["open"] and before == after

    discarded, before, after = run("discard_component_paste", batch + [{"frame": 64, "op": "open", "path": str(other)}] +
        click(68, "confirm-discard"), frames=78)
    assert not discarded["dirty"] and len(discarded["componentClipboard"]["entries"]) == 3 and before == after

    for scale in (1, 1.5, 2):
        for narrow in (False, True):
            actions = ([{"frame": 0, "op": "panel", "width": 210 * scale}] if narrow else []) + compact() + copies() + menu(32)
            name = f"layout_{scale}_{narrow}"
            report, before, after = run(name, actions, frames=42, scale=scale)
            image = ui.Image.open(ui.OUT / f"{name}.png")
            for target in ("component-paste", "component-add", "component-paste-choice:1", "component-clipboard-clear", "component-paste-confirm",
                           "2:component-copy", "2:component-delete", "2:/_enabled"):
                x1, y1, x2, y2 = report["controls"][target]
                assert 0 <= x1 < x2 <= image.width and 0 <= y1 < y2 <= image.height, (name, target, report["controls"][target])
            assert before == after
    print("All component clipboard GUI scenarios passed; screenshots and reports:", ui.OUT)


if __name__ == "__main__":
    main()
