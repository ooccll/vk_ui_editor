"""Exercise production AI commands through the GUI and isolated project files."""
import argparse
import json
import os
from pathlib import Path
from PIL import Image
import gui_workspace_tabs as tabs
from gui_node_move import fixture

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_commands"
PROJECT = OUT / "中文命令工程"
PREFABS = PROJECT / "assets/Prefab"
WORKING = PREFABS / "Working.prefab"
OTHER = PREFABS / "Other.prefab"


def action(frame, op, **kw):
    return dict(frame=frame, op=op, **kw)


def tool(frame, name, record=None, **kw):
    return action(frame, "ai-test-call", tool="prefab_" + name,
                  **({"recordAs": record} if record else {}), **kw)


def command(frame, name, parameters=None, **kw):
    envelope = kw.pop("envelope", {})
    return tool(frame, "execute_command", args=dict(command=name, parameters=parameters or {}, **envelope), **kw)


def setup():
    PREFABS.mkdir(parents=True, exist_ok=True)
    for index, path in enumerate((WORKING, OTHER), 1):
        data = fixture()
        if path == OTHER:
            data[6]["_name"] = "SourceBranch"
            data[6]["futureField"] = {"internal": {"__id__": 14}, "asset": {"__uuid__": "resource-preserved"}}
        path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
        path.with_suffix(".prefab.meta").write_text(json.dumps({
            "uuid": f"82000000-0000-4000-8000-{index:012d}", "importer": "prefab"
        }), encoding="utf-8")
    texture = PROJECT / "assets/Texture/input.png"
    texture.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", (16, 16), (40, 90, 180, 255)).save(texture)
    texture.with_suffix(".png.meta").write_text(json.dumps({"uuid":"texture-file", "importer":"texture", "type":"sprite", "subMetas":{
        "input":{"uuid":"20000000-0000-4000-8000-000000000000","rawTextureUuid":"texture-file","trimType":"auto","rawWidth":16,"rawHeight":16,"width":16,"height":16,"trimX":0,"trimY":0,"offsetX":0,"offsetY":0}
    }}), encoding="utf-8")
    (PROJECT / "UIAtlas2").mkdir(exist_ok=True)
    return WORKING.read_bytes(), OTHER.read_bytes()


def values(report):
    return [e["result"] for e in report["events"] if e["op"] == "ai-test-call"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--session-fixture", type=Path, help="ai_session_test.exe for offline CLI send checks")
    args = parser.parse_args()
    tabs.OUT = OUT
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")

    def run(name, actions, frames=75, saved=False):
        before, source = setup()
        # Completion evidence uses real read/geometry/image tools, not test flags.
        expanded, offset = [], 0
        for original in actions:
            item = dict(original, frame=original["frame"] + offset)
            if item.get("tool") == "prefab_finish_task":
                expanded.append(action(item["frame"], "ai-test-verify"))
                item["frame"] += 1
                offset += 1
            expanded.append(item)
        actions, frames = expanded, frames + offset
        report = tabs.run(args.exe, name, actions, root=PREFABS, source=WORKING,
                          reset=False, frames=frames)
        assert OTHER.read_bytes() == source, name + ": source file changed"
        if not saved:
            assert WORKING.read_bytes() == before, name + ": ordinary edit saved unexpectedly"
        return report

    start = [action(2, "new-tab", path=str(OTHER)), action(3, "wait-workspace-ready", tab=2),
             action(5, "activate-tab", tab=1), action(6, "ai-prompt", text="复制完整节点，保存预制并导出截图和节点 PNG"),
             action(7, "ai-test-begin"), tool(9, "get_capabilities", args={}), command(11, "workspace.list")]
    png = PROJECT / "flow.png"
    report = run("copy_edit_save_export", start + [
        command(13, "clipboard.write", {"text": "human clipboard"}),
        command(15, "node.copy_to", {"nodes": [{"id": 6}, {"id": 14}], "parent": {"id": 8}}, sourceTab=2),
        command(17, "property.apply", {"operations": [{"op": "set_property", "object": {"id": 8}, "path": "/_name", "value": "ChangedTarget"}]}),
        command(19, "component.copy", {"node": {"id": 6}, "component": {"id": 13}}),
        command(21, "component.paste", {"node": {"id": 16}}),
        command(23, "document.undo"), command(25, "document.redo"),
        command(27, "view.set", {"zoom": 1.25, "ruler": False, "names": True, "inspectorDocked": True}),
        command(29, "guides.set", {"horizontal": [40, 80], "vertical": [100], "visible": True}),
        command(31, "node.select", {"nodes": [{"id": 6}, {"id": 8}]}),
        command(33, "node.tree", {"all": True, "expanded": True}),
        command(35, "node.visibility", {"nodes": [{"id": 16}], "visible": False}),
        command(37, "measure.get"), command(39, "animation.list"), command(41, "log.read"),
        command(43, "document.save"), command(45, "export.screenshot", {"path": str(png)}),
        command(47, "export.node", {"node": {"id": 1}, "path": str(PROJECT / "node-png")}, record="export"),
        action(49, "wait", ms=300), tool(52, "wait_job", args={"timeoutMs": 0}, jobFrom="export"),
        tool(56, "finish_task", args={}), action(61, "ai-test-complete")], saved=True)
    results = values(report)
    assert report["ccreator"]["starts"] == 0, "document.save must remain a pure save for command clients"
    assert all(r.get("ok") for r in results), [r for r in results if not r.get("ok")]
    copied = next(r for r in results if r.get("command") == "node.copy_to")
    assert len(copied["roots"]) == 1
    root = copied["roots"][0]["id"]
    doc = tabs.pages(report)[1]["document"]
    nested = doc[root]["_children"][0]["__id__"]
    assert doc[root]["futureField"]["internal"]["__id__"] == nested
    assert doc[root]["futureField"]["asset"]["__uuid__"] == "resource-preserved"
    assert report["clipboard"] == "human clipboard", "direct copy consumed user clipboard"
    assert png.is_file() and Image.open(png).width > 0
    assert list((PROJECT / "node-png").glob("*.png"))
    assert not tabs.pages(report)[1]["dirty"] and not report["ai"]["busy"]

    report = run("ordinary_edits_stay_unsaved", start[:3] + [action(6, "ai-test-begin"),
        command(9, "workspace.list"), command(11, "node.copy_to", {"nodes": [{"id": 6}], "parent": {"id": 8}}, sourceTab=2),
        command(14, "node.copy", {"nodes": [{"id": 6}]}), command(17, "node.clipboard"),
        command(20, "node.paste", {"parent": {"id": 16}}), command(23, "node.duplicate", {"nodes": [{"id": 8}]}),
        command(26, "node.step", {"nodes": [{"id": 16}], "step": -1}),
        command(29, "node.move", {"nodes": [{"id": 16}], "target": {"id": 6}, "placement": "child"}),
        command(32, "node.cut", {"nodes": [{"id": 14}]}), command(35, "node.paste", {"parent": {"id": 8}}),
        command(38, "node.delete", {"nodes": [{"id": 16}]}), tool(42, "finish_task", args={}),
        action(48, "ai-test-complete")], frames=58)
    assert all(r.get("ok") for r in values(report)), values(report)
    assert tabs.pages(report)[1]["dirty"]

    if args.session_fixture:
        # Use the real Send button and session startup. ai-test-begin skips the CLI checks.
        for provider, name in enumerate(("kscc", "codex", "grok")):
            report = run("blank_send_" + name, [
                action(2, "new-tab"), action(6, "ai-config", provider=provider,
                                           exe=str(args.session_fixture.resolve()), model="fixture"),
                action(10, "ai-prompt", text="新建一个弹窗界面"),
                *tabs.click(14, "ai-send"), action(18, "ai-wait", timeoutMs=15000),
                action(21, "ai-test-state")], frames=27)
            ai = report["ai"]
            messages = [(m["role"], m["text"]) for history in ai["histories"].values() for m in history]
            assert ("你", "新建一个弹窗界面") in messages and ("AI", "HELLO") in messages, messages
            assert not ai["busy"] and ai["sentInitialContext"] is None
            assert not tabs.pages(report)[2]["untitled"]

    report = run("blank_workspace_discussion", [
        action(2, "new-tab"), action(5, "ai-prompt", text="先讨论奖励弹窗"),
        action(6, "ai-test-begin"), tool(8, "get_context", args={}),
        tool(10, "search_resources", args={"type": "cc.Prefab", "query": "Other"}, bridge=True, label="search"),
        action(15, "wait", ms=300), action(27, "ai-test-take-result", label="search"),
        action(30, "ai-test-complete"), action(32, "ai-prompt", text="第二页草稿"),
        action(34, "new-tab"), action(38, "ai-test-state"), action(40, "activate-tab", tab=2),
        action(44, "ai-test-state")], frames=50)
    context = next(e["result"] for e in report["events"] if e["op"] == "ai-test-call")
    taken = next(e for e in report["events"] if e["op"] == "ai-test-take-result")
    assert context["hasDocument"] is False and taken["ready"] and not taken["result"]["isError"]
    search = json.loads(taken["result"]["content"][-1]["text"])["data"]
    assert not search["loading"] and any(Path(item["path"]).name == OTHER.name for item in search["items"]), search
    other, original = [e for e in report["events"] if e["op"] == "ai-test-state"]
    assert other["currentConversation"] != original["currentConversation"]
    assert not other["draft"] and original["draft"] == "第二页草稿"
    assert all(not page["untitled"] and not page["dirty"] for page in tabs.pages(report).values())

    report = run("blank_workspace_create_continue", [
        action(2, "new-tab"), action(5, "ai-prompt", text="新建一个弹窗界面"), action(6, "ai-test-begin"),
        command(8, "document.new", record="popup"), tool(11, "wait_job", args={}, jobFrom="popup"),
        tool(13, "get_context", args={}), command(15, "node.create", {"parent": {"id": 1}, "name": "Title"}),
        tool(18, "finish_task", args={}), action(21, "ai-test-complete"),
        action(24, "ai-prompt", text="再加一个关闭按钮"), action(26, "ai-test-begin"),
        command(28, "node.create", {"parent": {"id": 1}, "name": "Close"}),
        tool(31, "finish_task", args={}), action(34, "ai-test-complete")], frames=42)
    results = values(report)
    assert all(r.get("ok") for r in results), results
    first, second = [e for e in report["events"] if e["op"] == "ai-test-begin"]
    assert "document.new" in first["ai"]["sentInstructions"] and first["ai"]["sentInitialContext"] is None
    assert first["currentConversation"] == second["currentConversation"]
    assert results[1]["result"]["workspaceId"] == report["activeWorkspace"] == 2
    assert results[1]["result"]["documentId"] == results[2]["documentId"] == second["ai"]["sentInitialContext"]["documentId"]
    pages = tabs.pages(report)
    assert len(pages) == 2 and not pages[1]["dirty"] and pages[2]["untitled"] and pages[2]["dirty"]
    assert {"Title", "Close"} <= {node.get("_name") for node in pages[2]["document"]}

    created = PROJECT / "assets/Prefab/CreatedByAI.prefab"
    created.unlink(missing_ok=True)
    report = run("blank_workspace_new_save", [action(2, "new-tab"),
        action(4, "ai-prompt", text="新建预制并保存"), action(5, "ai-test-begin"),
        tool(7, "get_context", args={}), command(9, "application.info"),
        command(11, "document.new", record="new"), tool(17, "wait_job", args={"timeoutMs": 0}, jobFrom="new", record="ready"),
        command(20, "property.apply", {"operations": [{"op": "set_property", "object": {"id": 1}, "path": "/_name", "value": "CreatedByAI"}]}, documentFrom="ready"),
        command(24, "document.save", {"path": str(created)}, documentFrom="ready"),
        tool(28, "finish_task", args={}), action(33, "ai-test-complete")], frames=45)
    assert all(r.get("ok") for r in values(report)), values(report)
    assert values(report)[0]["hasDocument"] is False
    assert json.loads(created.read_text(encoding="utf-8"))[1]["_name"] == "CreatedByAI"

    outside = OUT / "outside.png"
    outside.unlink(missing_ok=True)
    report = run("path_scope_requires_user_answer", [action(3, "ai-test-begin"),
        command(6, "export.screenshot", {"path": str(outside)}),
        action(10, "ai-answer", text="取消"), action(14, "ai-test-end")], frames=24)
    assert not outside.exists()
    assert values(report)[0]["error"]["code"] == "user_input_required"

    atlas = PROJECT / "UIAtlas2/AITest"
    atlas.mkdir(exist_ok=True)
    for file in atlas.glob("*.png"):
        file.unlink()
    report = run("atlas_file_commands", [action(3, "ai-prompt", text="管理图集，删除 renamed.png"),
        action(4, "ai-test-begin"), command(7, "atlas.configure", {"path": str(atlas)}),
        command(11, "atlas.list", {"path": str(PROJECT / "UIAtlas2")}),
        command(15, "atlas.import", {"path": str(atlas), "inputs": [str(PROJECT / "assets/Texture/input.png")]}),
        command(19, "atlas.rename", {"path": str(atlas / "input.png"), "name": "renamed.png"}),
        command(23, "atlas.delete", {"path": str(atlas / "renamed.png")}),
        command(27, "view.get"), tool(31, "finish_task", args={}), action(35, "ai-test-complete")], frames=45)
    assert all(r.get("ok") for r in values(report)), values(report)
    assert not (atlas / "renamed.png").exists()
    saved_node = PREFABS / "NodeSaved.prefab"
    saved_node.unlink(missing_ok=True)
    report = run("references_assets_and_node_save", [action(3, "ai-prompt", text="创建参考图，设置九宫格边距，另存节点为预制"),
        action(4, "ai-test-begin"), command(7, "reference.create", {"parent": {"id": 1}, "path": str(PROJECT / "assets/Texture/input.png")}),
        command(10, "reference.update", {"object": {"id": -2}, "x": 20, "y": 30, "width": 42, "height": 36, "opacity": 0.5}),
        command(13, "reference.move", {"object": {"id": -2}, "target": {"id": 8}, "placement": "child"}),
        tool(16, "get_tree", args={}), command(19, "asset.nine_slice", {"uuid": "20000000-0000-4000-8000-000000000000"}),
        command(22, "asset.nine_slice", {"uuid": "20000000-0000-4000-8000-000000000000", "left": 1, "right": 2, "top": 3, "bottom": 4}),
        command(25, "asset.preview", {"uuid": "20000000-0000-4000-8000-000000000000"}),
        command(26, "asset.preview", {"path": str(PROJECT / "assets/Texture/input.png")}),
        command(28, "asset.search", {"query": "input", "type": "cc.SpriteFrame"}, envelope={"requestId": "asset-query"}),
        action(30, "wait", ms=150),
        command(33, "asset.search", {"query": "input", "type": "cc.SpriteFrame"}, envelope={"requestId": "asset-query"}),
        command(36, "document.save_node", {"node": {"id": 6}, "path": str(saved_node)}),
        command(39, "reference.remove", {"object": {"id": -2}}), tool(43, "finish_task", args={}),
        action(48, "ai-test-complete")], frames=57)
    assert all(r.get("ok") for r in values(report)), [r for r in values(report) if not r.get("ok")]
    tree = next(r for r in values(report) if "nodes" in r)
    reference = next(n for n in tree["nodes"] if n["id"] == -2)
    assert reference["parent"] == 8 and reference["opacity"] == 0.5 and reference["width"] == 42
    meta = json.loads((PROJECT / "assets/Texture/input.png.meta").read_text(encoding="utf-8"))["subMetas"]["input"]
    assert [meta["borderLeft"], meta["borderRight"], meta["borderTop"], meta["borderBottom"]] == [1, 2, 3, 4]
    assert saved_node.is_file() and json.loads(saved_node.read_text(encoding="utf-8"))[1]["_name"] == "Branch"
    searches = [r for r in values(report) if r.get("command") == "asset.search"]
    assert searches[-1]["data"]["items"] and not searches[-1]["data"].get("loading", False)

    report = run("background_failure_is_reported", [action(3, "ai-prompt", text="导出节点图片"), action(4, "ai-test-begin"),
        command(7, "export.node", {"node": {"id": 8}, "path": str(PROJECT / "empty-node")}, record="failed-export"),
        action(10, "wait", ms=150), tool(13, "wait_job", args={}, jobFrom="failed-export"),
        action(18, "ai-test-complete")], frames=28)
    failed = values(report)[-1]
    assert not failed["ok"] and failed["status"] == "failed" and failed["error"]["code"] == "job_failed"
    assert not failed["result"]["ok"], "background failure was reported as success"

    report = run("search_and_workspace_commands", [action(3,"ai-prompt",text="重建索引并搜索预制，调整分页"), action(4,"ai-test-begin"),
        command(7,"search.rebuild",record="index"), action(10,"wait",ms=500), tool(13,"wait_job",args={},jobFrom="index"),
        command(17,"search.query",{"query":"Other"}), command(20,"search.results"),
        command(23,"document.open",{"path":str(OTHER)},record="opened"),
        tool(28,"wait_document",args={"timeoutMs":0},requestFrom="opened"), command(31,"search.similar"),
        command(34,"workspace.new",record="blank"), tool(40,"wait_job",args={},jobFrom="blank"),
        command(44,"workspace.activate",{"id":3}), command(48,"workspace.reorder",{"ids":[3,1,2]}),
        command(52,"workspace.close",{"id":3}), command(56,"workspace.directory",{"path":str(PREFABS)}),
        tool(61,"finish_task",args={}), action(66,"ai-test-complete")],frames=75)
    assert all(r.get("ok") for r in values(report)), [r for r in values(report) if not r.get("ok")]
    assert len(tabs.pages(report))==1 and tabs.pages(report)[1]["document"]==fixture(), "search replaced the task document or retained an unused AI background page"
    assert any(r.get("total",0)>0 for r in values(report)), "search returned no results"
    report=run("negative_save_intent",[action(3,"ai-prompt",text="修改标题，不保存"),action(4,"ai-test-begin"),
        command(7,"property.apply",{"operations":[{"op":"set_property","object":{"id":1},"path":"/_name","value":"Unsaved"}]}),
        command(10,"document.save"),action(14,"ai-answer",text="取消"),tool(18,"finish_task",args={}),action(23,"ai-test-complete")],frames=32)
    assert values(report)[1]["error"]["code"]=="user_input_required" and report["dirty"],"negative save intent granted file write permission"
    report=run("cli_completion_waits_for_background_jobs",[action(3,"ai-prompt",text="导出所有切图"),action(4,"ai-test-begin"),
        command(7,"export.slices",{"path":str(PROJECT/"early-done-slices")}),action(7,"ai-test-complete"),action(9,"ai-wait",timeoutMs=10000)],frames=32)
    messages=[m for history in report["ai"]["histories"].values() for m in history]
    assert not report["ai"]["busy"] and any("后台任务已完成" in m["text"] for m in messages),"CLI completion discarded a pending job result"
    assert list((PROJECT/"early-done-slices").rglob("*.png")),"background export did not finish"
    report = run("document_target_omission_single_document", [action(3, "ai-test-begin"),
        command(7, "measure.get", omitDocumentId=True), command(10, "node.tree", omitDocumentId=True),
        command(13, "node.create", {"parent": {"id": 1}, "name": "InferredTarget"}, omitDocumentId=True),
        tool(16, "apply_operations", args={"operations": [{"op": "set_property", "object": {"id": 1}, "path": "/_name", "value": "InferredBatch"}]}, omitDocumentId=True),
        action(20, "ai-test-verify"), tool(23, "finish_editing", args={}, omitDocumentId=True)], frames=35)
    results = values(report)
    assert all(r.get("ok") for r in results), results
    assert len({r["documentId"] for r in results}) == 1
    assert report["document"][1]["_name"] == "InferredBatch" and any(o.get("_name") == "InferredTarget" for o in report["document"] if isinstance(o, dict))

    pinned = command(7, "measure.get", envelope={"requestId": "pinned-read"}, omitDocumentId=True)
    replay = dict(pinned, frame=24)
    report = run("document_target_replay_after_open_and_tab_switch", [action(3, "ai-test-begin"), pinned,
        action(12, "new-tab", path=str(OTHER)), action(15, "wait-workspace-ready", tab=2), command(20, "workspace.list"), replay,
        command(27, "measure.get", omitDocumentId=True), command(30, "measure.get", documentTab=2)], frames=40)
    results = values(report)
    assert results[0]["ok"] and results[2]["ok"] and results[2]["replayed"] and results[2]["documentId"] == results[0]["documentId"]
    error = results[3]["error"]
    assert error["code"] == "invalid_arguments" and error["details"]["field"] == "documentId" and len(error["details"]["documents"]) == 2
    assert results[4]["ok"] and results[4]["documentId"] != results[0]["documentId"]
    assert report["activeWorkspace"] == 2 and all(not page["dirty"] for page in tabs.pages(report).values())

    report = run("document_target_never_infers_revision", [action(3, "ai-test-begin"),
        command(7, "node.create", {"parent": {"id": 1}, "name": "MustNotCreate"}, omitDocumentId=True, omitExpectedRevision=True)], frames=18)
    assert values(report)[0]["error"]["code"] == "invalid_arguments" and report["document"] == fixture() and not report["dirty"]
    print("All production AI command GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
