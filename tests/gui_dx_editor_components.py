"""Exercise DX component editing and persistence through the Inspector."""
import argparse
import ctypes
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

import gui_inspector_edit as ui
from gui_add_component import choose, fixture, open_menu
from gui_dx_button import act, export_binary
from gui_list_view import hover_click


ALPHA = "cc.FollowGlobalUIAlpha"
DRAG = "cc.ButtonTargetDrag"
NOTE = "cc.NodeLoadPrefab-EditorOnly"


def setup(root, dx):
    ui.PROJECT = root / "Tools/CocosCreator" / ("project_hd" if dx else "project")
    ui.PREFABS = ui.PROJECT / "assets/Fixtures"
    ui.PREFABS.mkdir(parents=True)
    profile = {"version": "2.4.9"}
    if dx:
        profile["ui_solution"] = "hd"
        (ui.PREFABS.parent / "Prefab").mkdir()
    (ui.PROJECT / "project.json").write_text(json.dumps(profile), encoding="utf-8")


def drag_fixture():
    data = fixture()
    data[1]["_components"] = [ui.ref(3)]
    data[1]["_children"] = [ui.ref(4), ui.ref(6)]
    data[1]["_prefab"] = ui.ref(2)
    return data + [
        {"__type__": "cc.LuaBind", "node": ui.ref(1), "_enabled": True, "scriptPath": "Fixtures/Drag.lua"},
        {**ui.node("Handle", parent=1, components=(5,)), "_prefab": ui.ref(7)},
        {"__type__": "cc.Button", "node": ui.ref(4), "_enabled": True},
        {**ui.node("MovePanel", parent=1), "_prefab": ui.ref(8)},
        {**data[2], "fileId": "handle"},
        {**data[2], "fileId": "target"},
    ]


def test_drag_area(exe, creator_project):
    data = drag_fixture()
    data[4]["_name"], data[6]["_name"] = "DragArea", "DragArea2"
    context = hover_click(3, "back") + hover_click(9, "node:1", button=1)
    actions = context + hover_click(15, "node-create-drag-area")
    actions += [act(23, "tree-checkpoint"), act(27, "undo"), act(31, "tree-checkpoint"),
                act(35, "redo"), act(39, "save")]
    report, _, after = ui.run(exe, "drag_area_create", actions, frames=45, data=data)
    created, undone = (item["document"] for item in report["events"] if item["op"] == "tree-checkpoint")
    assert undone == data
    node_id = created[1]["_children"][0]["__id__"]
    node = created[node_id]
    assert node["_name"] == "DragArea3" and node["_parent"] == ui.ref(1)
    assert report["nodeTree"]["open"]["1"] and f"node:{node_id}" in report["controls"]
    assert node["_contentSize"] == {"__type__": "cc.Size", "width": 300, "height": 40}
    button, extension, drag = (created[ref["__id__"]] for ref in node["_components"])
    assert button["__type__"] == "cc.Button" and button["_N$transition"] == 0 and button["_N$target"] is None
    assert extension["__type__"] == "cc.ButtonExt" and extension["clickSound"] == "" and not extension["_freedrag"]
    assert drag["__type__"] == DRAG and drag["dragTarget"] is None and drag["_enabled"]
    assert json.loads(after) == created and not report["dirty"]
    if creator_project:
        import _winapi
        _winapi.CreateJunction(str(creator_project / "packages"), str(ui.PROJECT / "packages"))
        engine = ui.PROJECT.parent / "engine"
        engine.mkdir()
        (engine / "package.json").write_text('{"version":"2.4.9"}', encoding="utf-8")
        settings = ui.PROJECT / "settings"
        settings.mkdir()
        (settings / "creator-luacpp-support.json").write_text('{"path":"../../../JX3Native/ui"}', encoding="utf-8")
        (ui.PROJECT.parents[2] / "JX3Native/ui").mkdir(parents=True)
        bind = export_binary(created, "luaBind")
        paths = {v["nodeName"]: v["nodePath"] for v in bind["variables"]}
        assert paths["_dragHandle_1"] == "DragArea3" and "_dragTarget_1" not in paths
        assert any(v["name"] == "_dragCount" and v["value"] == "1" for v in bind["constVariables"])


def browse_prefab(exe, name, data, target=None):
    import gui_new_prefab_native as native

    source = ui.PREFABS / "Working.prefab"
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    before = source.read_bytes()
    script, report = (ui.OUT / (name + suffix) for suffix in ("_script.json", ".json"))
    actions = ui.click(7, "3:/prefabPath:browse")
    if target is not None:
        actions += ui.click(18, "save")
    script.write_text(json.dumps(actions), encoding="utf-8")
    command = [str(exe), "--no-state", "--no-auto-index", "--ui-scale", "1", "--prefab-root", str(ui.PREFABS),
               "--open", str(source), "--inspect-node", "1", "--shot", str(ui.OUT / (name + ".png")),
               "--shot-frames", "28", "--edit-script", str(script), "--edit-report", str(report)]
    process = subprocess.Popen(command, cwd=ui.ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    user = native.USER
    user.IsWindowVisible.argtypes = [native.wintypes.HWND]

    def find_dialog():
        matches = []

        def visit(window, _):
            pid = native.wintypes.DWORD()
            user.GetWindowThreadProcessId(window, ctypes.byref(pid))
            if pid.value == process.pid and user.IsWindowVisible(window) and native.caption(window) == "选择预制":
                matches.append(window)
            return True

        user.EnumWindows(native.CALLBACK(visit), 0)
        return matches[0] if len(matches) == 1 else None

    try:
        dialog = native.wait_for(find_dialog, process)

        def control(kind, ids):
            return native.wait_for(lambda: next((child for child in native.children(dialog)
                if user.IsWindowVisible(child) and native.class_name(child) == kind and user.GetDlgCtrlID(child) in ids),
                None), process)

        if target is not None:
            filename = control("Edit", (1001, 1148))
            value = ctypes.create_unicode_buffer(str(target))
            assert user.SendMessageW(filename, 0x000C, 0, ctypes.cast(value, ctypes.c_void_p).value)  # WM_SETTEXT
        button = control("Button", (1 if target is not None else 2,))
        assert user.PostMessageW(button, 0x00F5, 0, 0)  # BM_CLICK
        output = process.communicate(timeout=15)[0]
        assert process.returncode == 0 and report.exists(), output.decode("utf-8", errors="replace")
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
    result = json.loads(report.read_text(encoding="utf-8"))
    failures = [event for event in result["events"] if event["error"]]
    assert not result["dirty"] and not failures, (name, failures)
    print(f"PASS {name}")
    return result, before, source.read_bytes()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--creator-project", type=Path)
    parser.add_argument("--drag-area-only", action="store_true")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_dx_editor_components"
    ui.OUT.mkdir(parents=True, exist_ok=True)

    def run(name, actions=(), data=None, inspect=1, frames=35):
        return ui.run(args.exe, name, actions, data=fixture() if data is None else data,
                      inspect=inspect, frames=frames)

    with TemporaryDirectory(prefix="dx_editor_components_") as folder:
        root = Path(folder)
        setup(root, dx=True)
        test_drag_area(args.exe, args.creator_project)
        if args.drag_area_only:
            setup(root, dx=False)
            vk, before, after = run("vk_node_menu", hover_click(3, "back") + hover_click(9, "node:1", button=1))
            assert "node-create" in vk["controls"] and "node-create-drag-area" not in vk["controls"] and before == after
            return

        alpha, original, saved = run("alpha_save", choose(ALPHA) + ui.click(22, "3:/_enabled") + ui.click(28, "save"))
        saved_alpha = json.loads(saved)
        assert original != saved and not alpha["dirty"]
        assert saved_alpha[3]["__type__"] == ALPHA and saved_alpha[3]["_enabled"] is False
        reopened, before, after = run("alpha_reopen", data=saved_alpha)
        assert before == after and not reopened["dirty"] and reopened["document"][3] == saved_alpha[3]

        drag, _, saved = run("drag_default", choose(DRAG) + ui.click(26, "save"), data=drag_fixture(), inspect=4)
        saved_drag = json.loads(saved)
        assert saved_drag[4]["_components"] == [ui.ref(5), ui.ref(9)] and not drag["dirty"]
        assert saved_drag[9]["__type__"] == DRAG and saved_drag[9]["dragTarget"] is None
        assert drag["propertyLabels"]["9:/dragTarget:value"] == "默认拖动界面根"

        choose_target = [{"frame": 2, "op": "scroll", "y": 100000}] + ui.click(5, "9:/dragTarget:choose")
        choose_target += ui.text_edit(9, "reference-search", "MovePanel", False)
        choose_target += ui.click(18, "node-choice:6") + ui.click(23, "reference-confirm")
        custom_drag, _, saved = run("drag_explicit_target", choose_target + ui.click(30, "save"), data=saved_drag, inspect=4)
        saved_drag = json.loads(saved)
        assert saved_drag[9]["dragTarget"] == ui.ref(6) and not custom_drag["dirty"]
        reopened, before, after = run("drag_reopen", data=saved_drag, inspect=4)
        assert before == after and not reopened["dirty"] and reopened["propertyLabels"]["9:/dragTarget:value"] == "MovePanel"

        note_path = "Fixtures/目标.prefab"
        (ui.PREFABS / "目标.prefab").write_text(json.dumps(fixture()), encoding="utf-8")
        nested_uuid = "10000000-0000-4000-8000-000000000012"
        (ui.PREFABS / "目标.prefab.meta").write_text(json.dumps({"uuid": nested_uuid, "importer": "prefab"}),
                                                       encoding="utf-8")
        note, _, saved = run("note_save", choose(NOTE) + ui.text_edit(22, "3:/prefabPath", note_path) +
                             ui.click(32, "save"), frames=38)
        saved_note = json.loads(saved)
        assert saved_note[3]["__type__"] == NOTE and saved_note[3]["_objFlags"] == 16
        assert saved_note[3]["prefabPath"] == note_path and not note["dirty"]
        reopened, before, after = run("note_reopen", data=saved_note)
        assert before == after and not reopened["dirty"] and reopened["document"][3] == saved_note[3]
        assert "3:/prefabPath:browse" in reopened["controls"] and reopened["document"][1]["_children"] == []
        saved_note[3]["prefabPath"] = ""
        _, before, after = browse_prefab(args.exe, "note_browse", saved_note, ui.PREFABS / "目标.prefab")
        saved_note = json.loads(after)
        assert before != after and saved_note[3]["prefabPath"] == note_path
        cancelled, before, after = browse_prefab(args.exe, "note_browse_cancel", saved_note)
        assert before == after and cancelled["document"][3]["prefabPath"] == note_path

        nested = fixture()
        instance = ui.node("Instance", parent=1)
        del instance["_components"]
        instance["_prefab"] = ui.ref(4)
        nested[1]["_children"] = [ui.ref(3)]
        nested.extend([instance, {"__type__": "cc.PrefabInfo", "root": ui.ref(3),
                                 "asset": {"__uuid__": nested_uuid}, "sync": True}])
        blocked, before, after = run("nested_source_protected", choose(ALPHA), data=nested, inspect=3)
        assert before == after and not blocked["dirty"] and "_components" not in blocked["document"][3]

        setup(root, dx=False)
        vk, before, after = run("vk_node_menu", hover_click(3, "back") + hover_click(9, "node:1", button=1))
        assert "node-create" in vk["controls"] and "node-create-drag-area" not in vk["controls"] and before == after
        vk, before, after = run("vk_menu", open_menu() + ui.text_edit(6, "component-search", ".", False))
        assert "component-search" in vk["controls"] and before == after and not vk["dirty"]
        assert "component-choice:cc.Button" in vk["controls"]
        assert all("component-choice:" + component not in vk["controls"] for component in (ALPHA, DRAG, NOTE))


if __name__ == "__main__":
    main()
