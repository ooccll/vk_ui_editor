"""Exercise the AI panel, real editor command dispatch and document locks in ImGui.

The ai-test-* hooks replace only the long-running CLI: mutations still pass through
EditorCommands and the production callbacks, view repair, render and undo paths.
No provider account or model request is required.
"""
import argparse
import base64
import io
import json
import os
from pathlib import Path

from PIL import Image, ImageDraw

import gui_workspace_tabs as tabs
from gui_inspector_edit import text_edit
from gui_list_view import hover_click
from gui_node_move import fixture
from gui_node_multiselect import choose

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_panel"
PREFABS = OUT / "中文 AI 工程/assets/Prefab"
WORKING = PREFABS / "Working.prefab"
OTHER = PREFABS / "Other.prefab"
RESOURCE_UUID = "81000000-0000-4000-8000-000000000001"


def reset_files():
    PREFABS.mkdir(parents=True, exist_ok=True)
    for path, text in ((WORKING, "Original"), (OTHER, "Other")):
        data = fixture()
        data[2]["_string"] = data[2]["_N$string"] = text
        path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
        path.with_suffix(path.suffix + ".meta").write_text(json.dumps({
            # Prefabs must not shadow the sprite UUID during catalog de-duplication.
            "uuid": "82000000-0000-4000-8000-00000000000" + str(1 if path == WORKING else 2),
            "importer": "prefab"
        }, ensure_ascii=False), encoding="utf-8")
    image = PREFABS.parent / "Texture/AI 测试资源.png"
    image.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", (8, 8), (90, 150, 220, 255)).save(image)
    image.with_suffix(".png.meta").write_text(json.dumps({
        "uuid": "81000000-0000-4000-8000-000000000000", "importer": "texture", "type": "sprite", "subMetas": {
            "AI 测试资源": {"uuid": RESOURCE_UUID, "trimType": "auto", "rawTextureUuid": "81000000-0000-4000-8000-000000000000", "rawWidth": 8, "rawHeight": 8,
                            "width": 8, "height": 8, "trimX": 0, "trimY": 0, "offsetX": 0, "offsetY": 0},
            "InitialSprite": {"uuid": "20000000-0000-4000-8000-000000000000", "trimType": "auto", "rawTextureUuid": "81000000-0000-4000-8000-000000000000", "rawWidth": 8, "rawHeight": 8,
                            "width": 8, "height": 8, "trimX": 0, "trimY": 0, "offsetX": 0, "offsetY": 0}
        }
    }, ensure_ascii=False), encoding="utf-8")
    large = OUT / "AI 大参考图.png"
    large_image = Image.new("RGBA", (3000, 2000), (24, 30, 48, 255))
    draw = ImageDraw.Draw(large_image)
    for x in range(0, 3000, 120):
        draw.rectangle((x, 0, min(2999, x + 59), 1999), fill=(42 + (x // 120) % 5 * 18, 96, 168, 255))
    draw.rectangle((420, 260, 1260, 760), fill=(235, 190, 72, 255), outline=(255, 255, 255, 255), width=8)
    draw.rectangle((1680, 1120, 2520, 1660), fill=(72, 186, 126, 255), outline=(255, 255, 255, 255), width=8)
    large_image.save(large)


def action(frame, op, **kwargs):
    return {"frame": frame, "op": op, **kwargs}


def call(frame, tool, **args):
    return action(frame, "ai-test-call", tool="prefab_" + tool, args=args)


def edit(frame, value, node=2, path="/_string"):
    return call(frame, "apply_operations", operations=[{
        "op": "set_property", "object": {"id": node}, "path": path, "value": value
    }])


def responses(report):
    return [event["result"] for event in report["events"] if event["op"] == "ai-test-call"]


def workspace_key(path):
    return str(Path(path).resolve()).replace("\\", "/").lower()


def success(result):
    assert result.get("ok"), result
    return result


def screenshot(result):
    data = success(result)["data"]
    image = next(item for item in data["content"] if item["type"] == "image")
    assert image["mimeType"] == "image/png"
    png = base64.b64decode(image["data"], validate=True)
    assert png.startswith(b"\x89PNG\r\n\x1a\n")
    bitmap = Image.open(io.BytesIO(png)).convert("RGBA")
    assert bitmap.size == (data["width"], data["height"])
    return bitmap


def completion_checks(run):
    raw_run = run

    def run(name, actions=(), **kwargs):
        # These legacy lifecycle cases finish only after actual production readback.
        expanded, offset, edited = [], 0, False
        for original in actions:
            item = dict(original, frame=original["frame"] + offset)
            tool = item.get("tool", "")
            if tool == "prefab_finish_editing" and edited:
                expanded.append(action(item["frame"], "ai-test-verify"))
                item["frame"] += 1
                offset += 1
            expanded.append(item)
            if tool == "prefab_apply_operations":
                edited = True
                if item.get("args", {}).get("finishEditing") and "failed_last_batch" not in name:
                    expanded += [action(item["frame"] + 1, "ai-test-verify"), call(item["frame"] + 2, "finish_editing")]
                    offset += 2
        return raw_run(name, expanded, **kwargs)

    last = edit(5, "AI completed")
    last["args"]["finishEditing"] = True
    # Keep the simulated CLI alive after completion to exercise unlocked editing during cleanup.
    unlocked = run("finish_unlocks_before_cli_exit", [action(3, "ai-test-begin"), last,
        action(7, "ai-test-state"), action(9, "undo"), action(11, "ai-test-state"),
        action(13, "redo"), call(15, "apply_operations", operations=[{
            "op": "set_property", "object": {"id": 2}, "path": "/_string", "value": "late overwrite"}]),
        action(17, "ai-test-text", text="UNWANTED_COMPLETION_REPORT"), action(19, "ai-test-state")])
    states = [e for e in unlocked["events"] if e["op"] == "ai-test-state"]
    assert states[0]["ai"]["busy"] and states[0]["ai"]["editingFinished"] and not states[0]["ai_busy"]
    assert states[1]["document"] == fixture() and not states[1]["dirty"]
    assert unlocked["document"][2]["_string"] == "AI completed"
    assert responses(unlocked)[-1]["error"]["code"] == "editing_finished"
    messages = [m for items in unlocked["ai"]["histories"].values() for m in items]
    assert not any("UNWANTED_COMPLETION_REPORT" in m["text"] for m in messages)
    assert sum(m["role"] == "完成" for m in messages) == 1
    assert unlocked["ai"]["summary"]["propertiesChanged"] == 1

    manual = run("finish_allows_manual_properties", [action(3, "ai-test-begin"), last] +
        text_edit(9, "2:/_string", "Human edit after AI", enter=False) + hover_click(17, "1:/_name") + [call(22, "apply_operations", operations=[{
            "op": "set_property", "object": {"id": 2}, "path": "/_string", "value": "late"}])])
    assert manual["ai"]["busy"] and manual["document"][2]["_string"] == "Human edit after AI"
    assert responses(manual)[-1]["error"]["code"] == "editing_finished"

    saved = run("finish_allows_save_during_cleanup", [action(3, "ai-test-begin"), last,
        action(9, "save"), action(13, "ai-test-state")], saved=True)
    assert saved["ai"]["busy"] and not saved["dirty"]
    assert json.loads(WORKING.read_text(encoding="utf-8"))[2]["_string"] == "AI completed"

    finished = run("finish_only_keeps_history", [action(3, "ai-test-begin"), edit(5, "one change"),
        call(7, "finish_editing"), action(10, "undo")])
    assert finished["ai"]["editingFinished"] and finished["document"] == fixture()
    no_change = run("finish_without_changes", [action(3, "ai-test-begin"), call(5, "finish_editing")])
    assert no_change["ai"]["editingFinished"] and not no_change["dirty"] and not no_change["canUndo"]

    # A question sent in Execute mode must still receive its answer if the model
    # mistakenly finishes a no-edit turn before writing the explanation.
    answer = "这是一个全屏预制，包含左侧导航和右侧内容区域。"
    explained = run("no_edit_finish_keeps_answer", [action(1, "ai-config"), action(2, "ai-prompt", text="这是什么"),
        action(3, "ai-test-begin"), action(4, "ai-test-text", text="\n\n"),
        call(5, "finish_editing"), action(7, "ai-test-state"),
        action(9, "ai-test-text", text=answer, delta=True), action(11, "ai-test-state"),
        action(13, "ai-test-complete")])
    pending = [e for e in explained["events"] if e["op"] == "ai-test-state"]
    assert all(e["ai"]["busy"] and not e["ai_busy"] for e in pending)
    history = [m for items in explained["ai"]["histories"].values() for m in items]
    assert any(m["role"] == "AI" and answer in m["text"] for m in history)
    assert all("ai-message:" + str(m["id"]) in explained["controls"]
               for m in history if m["role"] == "AI" and answer in m["text"])
    assert sum(m["role"] == "完成" for m in history) == 1
    assert not explained["ai"]["busy"] and not explained["dirty"]
    assert responses(explained)[0]["message"]

    failed = edit(5, 999, node=1, path="/_opacity")
    failed["args"]["finishEditing"] = True
    rejected = run("failed_last_batch_keeps_lock", [action(3, "ai-test-begin"), failed, action(8, "ai-test-state")])
    assert not rejected["ai"]["editingFinished"] and not rejected["dirty"]
    assert next(e for e in rejected["events"] if e["op"] == "ai-test-state")["ai_busy"]


def lifecycle_checks(run):
    invalid = run("invalid_shared_draft_prevents_start", text_edit(3, "1:/_contentSize/width", "1.2.3", enter=False) + [
        action(12, "new-tab", path=str(WORKING)), action(17, "ai-test-begin")])
    attempt = next(event for event in invalid["events"] if event["op"] == "ai-test-begin")
    assert not attempt["started"] and not invalid["ai"]["busy"]
    assert tabs.pages(invalid)[1]["drafts"] and invalid["activeWorkspace"] == 1
    assert all(page["document"][1]["_contentSize"]["width"] == 320 for page in tabs.pages(invalid).values())

    closed = run("close_last_target_stops_and_confirms", [action(3, "ai-test-begin"), edit(5, "Keep before close"),
        action(9, "close-tab"), action(14, "ai-test-state")] + hover_click(18, "confirm-cancel"))
    assert not closed["ai"]["busy"] and closed["dirty"] and len(tabs.pages(closed)) == 1
    assert Path(closed["current"]) == WORKING.resolve() and not closed["unsavedPopup"]
    assert closed["document"][2]["_string"] == "Keep before close"
    discarded = run("close_last_target_discard", [action(3, "ai-test-begin"), edit(5, "Discard on close"),
        action(9, "close-tab")] + hover_click(18, "confirm-discard"))
    assert not discarded["ai"]["busy"] and not discarded["current"] and not discarded["unsavedPopup"]

    shared_close = run("close_one_shared_target_continues", [action(2, "new-tab", path=str(WORKING)),
        action(5, "ai-test-begin"), edit(7, "Shared remains"), action(11, "close-tab", tab=1),
        call(16, "get_context"), edit(19, "Still running")])
    assert shared_close["ai"]["busy"] and len(tabs.pages(shared_close)) == 1
    assert shared_close["document"][2]["_string"] == "Still running" and shared_close["dirty"]

    switched = run("open_other_file_stops_original_task", [action(3, "ai-test-begin"), edit(5, "Before switching")] +
                   hover_click(10, "result:Other") + hover_click(18, "confirm-cancel"))
    assert not switched["ai"]["busy"] and Path(switched["current"]) == WORKING.resolve() and switched["dirty"]

    deleted = run("delete_ai_selected_node_restores_selection", [action(2, "inspect", id=8),
        action(5, "ai-test-begin"), call(8, "apply_operations", operations=[{"op": "delete_node", "node": {"id": 8}}])])
    success(responses(deleted)[0])
    assert deleted["document"][8] is None and deleted["selected"] == 1
    assert deleted["nodeTree"]["selectedNodes"] == [1] and deleted["ai"]["busy"]

    new_id = len(fixture())
    reused = run("reused_node_id_clears_old_selection_and_visibility", [action(3, "ai-test-begin"),
        call(5, "apply_operations", operations=[{"op": "create_node", "parent": {"id": 1}, "name": "Before"}]),
        action(9, "inspect", id=new_id)] + hover_click(13, "back") + hover_click(19, "visibility:" + str(new_id)) + [
        call(25, "apply_operations", operations=[{"op": "delete_node", "node": {"id": new_id}},
            {"op": "create_node", "parent": {"id": 1}, "name": "After"}])], frames=42)
    for result in responses(reused):
        success(result)
    assert reused["document"][new_id]["_name"] == "After"
    assert reused["selected"] == 1 and reused["nodeTree"]["selectedNodes"] == [1]
    assert new_id not in tabs.pages(reused)[1]["hidden"]

    state = OUT / "restored_shared_state.json"
    run("save_shared_active_second", [action(2, "new-tab", path=str(WORKING)), action(7, "save-session")], state=state)
    restored = run("restored_shared_uses_ready_view", [action(4, "ai-test-begin"), call(7, "capture_screenshot")] +
        [call(frame, "search_resources", query="AI 测试资源", type="cc.SpriteFrame") for frame in (10, 20, 35)],
        state=state, restore=True, frames=46)
    assert restored["activeWorkspace"] == 2
    screenshot(responses(restored)[0])
    ready = [success(item)["data"] for item in responses(restored)[1:] if not item.get("data", {}).get("loading", True)]
    assert ready and any(item["uuid"] == RESOURCE_UUID for item in ready[-1]["items"])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--lifecycle-only", action="store_true", help="Run only cancellation, draft and structural identity cases")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    tabs.OUT = OUT
    tabs.reset_files = reset_files
    OUT.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "node_bridge")

    def run(name, actions=(), frames=48, scale=1, saved=False, **kwargs):
        result = tabs.run(args.exe, name, actions, frames=frames, scale=scale,
                          root=PREFABS, source=WORKING, **kwargs)
        if not saved:
            stored = json.loads(WORKING.read_text(encoding="utf-8"))
            assert stored == fixture(), name + ": AI or blocked save changed prefab on disk"
        return result

    if args.lifecycle_only:
        lifecycle_checks(run)
        print("All AI lifecycle GUI checks passed.", flush=True)
        return

    for scale in (1, 1.5, 2):
        panel = run("left_ai_tab_" + str(scale), hover_click(4, "left-tab-ai") +
                    hover_click(8, "list-panel-toggle") + hover_click(12, "list-panel-toggle"), scale=scale)
        assert tabs.pages(panel)[1]["ai_panel_selected"]
        assert all(name in panel["controls"] for name in (
            "left-tab-prefabs", "left-tab-ai", "ai-provider", "ai-model", "ai-history", "ai-input", "ai-send"))
        assert not panel["ai"]["busy"] and not panel["listPanelCollapsed"]
        controls = panel["controls"]
        assert "list-panel-title" not in controls and "list-view-flat" not in controls
        toggle = controls["list-panel-toggle"]
        for name in ("left-tab-prefabs", "left-tab-ai"):
            rect = controls[name]
            assert rect[2] <= toggle[0]
            assert abs((rect[1] + rect[3] - toggle[1] - toggle[3]) / 2) <= scale
        assert controls["ai-provider"][1] > toggle[3]
        returned = run("left_prefab_tab_" + str(scale), hover_click(4, "left-tab-ai") +
                       hover_click(9, "left-tab-prefabs"), scale=scale)
        assert not tabs.pages(returned)[1]["ai_panel_selected"]
        assert "result:Other" in returned["controls"]

    baseline = run("baseline")
    # Frozen selection is sent with the request; the live tree remains usable.
    selected = run("frozen_multiselection", hover_click(3, "back") + hover_click(8, "node-arrow:1") + choose(13, 6) +
                   choose(19, 16, "ctrl") + [action(24, "ai-test-begin"), call(26, "get_context")] +
                   choose(31, 8) + [call(36, "get_context")])
    contexts = responses(selected)
    assert len(contexts) == 2
    for context in contexts:
        success(context)
        assert context["mode"] == "execute"
        assert [node["id"] for node in context["selectedNodes"]] == [6, 16]
        assert Path(context["cwd"]) == PREFABS.resolve()
    assert selected["nodeTree"]["selectedNodes"] == [8]
    assert selected["ai"]["busy"] and Path(selected["ai"]["target"]) == WORKING.resolve()

    # AI opens another prefab in a background-owned page. The user's active page
    # remains unchanged, the page becomes ready, and the owner marker is visible
    # in the workspace report for lifecycle cleanup.
    other_request = "open:" + workspace_key(OTHER)
    background = run("ai_background_document", [
        action(3, "ai-test-begin"),
        call(8, "search_resources", query="Other", type="cc.Prefab"),
        call(20, "search_resources", query="Other", type="cc.Prefab"),
        call(32, "search_resources", query="Other", type="cc.Prefab"),
        call(44, "open_document", path=str(OTHER)),
        call(64, "wait_document", requestId=other_request),
        call(82, "wait_document", requestId=other_request),
        call(94, "list_documents")], frames=108)
    background_pages = tabs.pages(background)
    assert background["activeWorkspace"] == 1
    assert background_pages[1]["current"] == str(WORKING.resolve())
    assert len(background_pages) == 2 and background_pages[2]["aiOwned"] and background_pages[2]["loadingStatus"] == "ready"
    background_results = responses(background)
    assert any(workspace_key(item.get("path", "")) == workspace_key(str(OTHER.resolve()))
               for result in background_results for item in result.get("data", {}).get("items", []))
    assert success(background_results[-1])["documents"][1]["active"] is False

    missing = run("ai_background_document_missing", [
        action(3, "ai-test-begin"),
        call(8, "open_document", path=str(PREFABS / "Missing.prefab"))])
    missing_result = responses(missing)[0]
    assert not missing_result["ok"] and missing_result["error"]["code"] == "path_not_searched"
    assert len(tabs.pages(missing)) == 1 and missing["activeWorkspace"] == 1

    broken_path = PREFABS / "Broken.prefab"
    broken_request = "open:" + workspace_key(broken_path)
    broken = run("ai_background_document_load_failure", [
        action(3, "external-write", path=str(broken_path), document={"not": "a prefab"}),
        action(4, "external-write", path=str(broken_path) + ".meta", document={"uuid": "81000000-0000-4000-8000-000000000099", "importer": "prefab"}),
        action(8, "ai-test-begin"),
        call(16, "search_resources", query="Broken", type="cc.Prefab"),
        call(28, "search_resources", query="Broken", type="cc.Prefab"),
        call(40, "search_resources", query="Broken", type="cc.Prefab"),
        call(52, "open_document", path=str(broken_path)),
        call(72, "wait_document", requestId=broken_request),
        call(90, "wait_document", requestId=broken_request)], frames=108)
    broken_results = responses(broken)
    assert any(not result.get("ok", True) and result["error"]["code"] == "load_failed" for result in broken_results)
    assert len(tabs.pages(broken)) == 1 and broken["activeWorkspace"] == 1

    # Finishing the turn closes an untouched AI-owned background page.
    cleaned = run("ai_background_document_cleanup", [
        action(3, "ai-test-begin"),
        call(8, "search_resources", query="Other", type="cc.Prefab"),
        call(20, "search_resources", query="Other", type="cc.Prefab"),
        call(32, "search_resources", query="Other", type="cc.Prefab"),
        call(44, "open_document", path=str(OTHER)),
        call(64, "wait_document", requestId=other_request),
        call(82, "wait_document", requestId=other_request),
        action(94, "ai-test-complete")], frames=112)
    assert len(tabs.pages(cleaned)) == 1 and cleaned["activeWorkspace"] == 1

    # A user visit takes ownership of the AI page, so turn cleanup preserves it.
    visited = run("ai_background_document_user_visit", [
        action(3, "ai-test-begin"),
        call(8, "search_resources", query="Other", type="cc.Prefab"),
        call(20, "search_resources", query="Other", type="cc.Prefab"),
        call(32, "search_resources", query="Other", type="cc.Prefab"),
        call(44, "open_document", path=str(OTHER)),
        call(64, "wait_document", requestId=other_request),
        call(82, "wait_document", requestId=other_request),
        action(90, "activate-tab", tab=2),
        action(98, "ai-test-complete")], frames=118)
    visited_pages = tabs.pages(visited)
    assert visited["activeWorkspace"] == 2 and visited_pages[2]["aiOwned"] and visited_pages[2]["aiUserVisited"]

    # Temporary reference-image nodes expose exact geometry and source pixels through
    # the AI tools, independent of the 0.5 canvas blend.
    reference_image = PREFABS.parent / "Texture/AI 测试资源.png"
    reference_token = (1 << 52) | 2  # reference::Scene::temporaryToken(-2)，可被 double 精确表示
    reference = run("reference_node_is_readable", [
        action(3, "drop-files", target="preview-view", paths=[str(reference_image)]),
        action(10, "ai-test-begin"),
        call(16, "get_tree"),
        call(22, "get_context"),
        call(28, "capture_node_screenshot", object={"id": -2, "token": reference_token}),
        call(34, "inspect_node_visual", object={"id": -2, "token": reference_token}, sample={"x": 0.5, "y": 0.5})])
    assert reference["temporaryReferences"] and reference["temporaryReferences"][0]["id"] == -2
    reference_results = responses(reference)
    reference_tree = success(reference_results[0])["nodes"]
    reference_row = next(node for node in reference_tree if node["id"] == -2)
    assert reference_row["kind"] == "referenceImage" and reference_row["readOnly"] and reference_row["token"] == reference_token
    reference_context = success(reference_results[1])["selectedNodes"]
    assert any(node["id"] == -2 for node in reference_context), reference_context
    reference_shot = success(reference_results[2])["data"]
    assert reference_shot["node"]["kind"] == "referenceImage" and reference_shot["bounds"]["width"] > 0
    reference_visual = success(reference_results[3])["data"]
    assert reference_visual["source"]["available"] and reference_visual["source"]["kind"] == "referenceImage"
    assert reference_visual["source"]["mode"] == "nativeFull"
    assert reference_visual["source"]["originalWidth"] == 8 and reference_visual["source"]["originalHeight"] == 8
    reference_source = base64.b64decode(reference_visual["content"][0]["data"], validate=True)
    assert Image.open(io.BytesIO(reference_source)).size == (8, 8)

    large_reference_image = OUT / "AI 大参考图.png"
    large_reference = run("large_reference_overview", [
        action(3, "drop-files", target="preview-view", paths=[str(large_reference_image)]),
        action(10, "ai-test-begin"),
        call(18, "inspect_node_visual", object={"id": -2, "token": reference_token})])
    large_visual = success(responses(large_reference)[0])["data"]
    large_source = large_visual["source"]
    assert large_source["mode"] == "overview" and large_source["originalWidth"] == 3000 and large_source["originalHeight"] == 2000
    overview = Image.open(io.BytesIO(base64.b64decode(large_visual["content"][0]["data"], validate=True)))
    assert overview.size == (large_source["sentWidth"], large_source["sentHeight"])
    assert overview.size != (large_source["originalWidth"], large_source["originalHeight"])
    assert large_visual["node"]["imageWidth"] == 3000 and large_visual["node"]["imageHeight"] == 2000
    assert large_visual["node"]["width"] == 3000 and large_visual["node"]["height"] == 2000

    large_region = run("large_reference_native_region", [
        action(3, "drop-files", target="preview-view", paths=[str(large_reference_image)]),
        action(10, "ai-test-begin"),
        call(18, "inspect_node_visual", object={"id": -2, "token": reference_token},
             region={"x": 420, "y": 260, "width": 840, "height": 500})])
    region_visual = success(responses(large_region)[0])["data"]
    region_source = region_visual["source"]
    assert region_source["mode"] == "nativeRegion" and region_source["region"] == {"x": 420, "y": 260, "width": 840, "height": 500}
    region_image = Image.open(io.BytesIO(base64.b64decode(region_visual["content"][0]["data"], validate=True))).convert("RGBA")
    expected_region = Image.open(large_reference_image).convert("RGBA").crop((420, 260, 1260, 760))
    assert region_image.size == expected_region.size and region_image.tobytes() == expected_region.tobytes()

    # Real keyboard and inspector controls cannot alter the document while AI owns it.
    locked = run("manual_save_undo_and_inputs_blocked", [action(3, "ai-test-begin"), edit(5, "AI owns document"),
        action(8, "save")] + hover_click(10, "save-error-ok") + [action(13, "undo"), action(15, "redo")] +
        tabs.key(18, "ctrl+s") + hover_click(22, "save-error-ok") + tabs.key(26, "ctrl+z") +
        text_edit(30, "1:/_contentSize/width", "999") + hover_click(40, "back") +
        hover_click(46, "node-arrow:1") + choose(52, 8) + tabs.key(57, "del") + tabs.key(61, "ctrl+d") + tabs.key(65, "ctrl+x"), frames=74)
    assert locked["ai"]["busy"] and locked["dirty"] and locked["canUndo"]
    assert locked["document"][2]["_string"] == "AI owns document"
    assert locked["document"][1]["_contentSize"]["width"] == 320
    assert len(locked["document"]) == len(fixture()) and locked["document"][8] == fixture()[8]
    assert not locked["drafts"]
    assert locked["imageHash"] != baseline["imageHash"]

    shared_actions = [action(2, "new-tab", path=str(WORKING)), action(4, "new-tab", path=str(OTHER)),
        action(6, "activate-tab", tab=1), action(8, "ai-test-begin"), edit(10, "AI shared"),
        action(13, "activate-tab", tab=2), action(15, "undo"), action(17, "save")] + hover_click(20, "save-error-ok") + [
        action(24, "activate-tab", tab=3), call(26, "get_context"), edit(28, "Still original target"),
        action(31, "set", id=2, path="/_string", value="Independent manual edit"), action(33, "save")]
    shared = run("shared_document_lock_and_target_binding", shared_actions, frames=45)
    pages = tabs.pages(shared)
    assert shared["activeWorkspace"] == 3 and shared["ai"]["busy"]
    assert pages[1]["ai_busy"] and pages[2]["ai_busy"] and not pages[3]["ai_busy"]
    assert pages[1]["document"][2]["_string"] == pages[2]["document"][2]["_string"] == "Still original target"
    assert pages[1]["dirty"] and pages[2]["dirty"] and not pages[3]["dirty"]
    assert pages[3]["document"][2]["_string"] == "Independent manual edit"
    assert Path(responses(shared)[1]["path"]) == WORKING.resolve()
    assert json.loads(OTHER.read_text(encoding="utf-8"))[2]["_string"] == "Independent manual edit"

    stopped = run("stop_retains_unsaved_edit", hover_click(3, "left-tab-ai") +
                  [action(6, "ai-test-begin"), edit(8, "Retained after stop")] + hover_click(12, "ai-stop"))
    assert not stopped["ai"]["busy"] and stopped["dirty"] and stopped["canUndo"]
    assert stopped["document"][2]["_string"] == "Retained after stop"
    undone = run("stop_then_undo", [action(3, "ai-test-begin"), edit(5, "Undo after stop"),
                 action(9, "ai-stop"), action(13, "undo")])
    assert not undone["ai"]["busy"] and not undone["dirty"] and undone["canRedo"]
    assert undone["document"] == fixture()
    saved = run("explicit_save_after_stop", [action(3, "ai-test-begin"), edit(5, "Explicitly saved"),
                action(9, "ai-test-end"), action(13, "save")], saved=True)
    assert not saved["dirty"] and json.loads(WORKING.read_text(encoding="utf-8"))[2]["_string"] == "Explicitly saved"

    captures = run("screenshots_follow_unsaved_revisions", [action(3, "ai-test-begin"), call(5, "capture_screenshot"),
        edit(8, "VISIBLE AI CHANGE"), call(9, "capture_screenshot")], frames=20)
    results = responses(captures)
    first, second = screenshot(results[0]), screenshot(results[2])
    assert first.size == second.size and first.tobytes() != second.tobytes()
    assert results[2]["revision"] > results[0]["revision"]
    assert tabs.pages(captures)[1]["rendered_revision"] == tabs.pages(captures)[1]["document_revision"]

    node_visual = run("node_visual_tools", [action(3, "ai-test-begin"),
        call(5, "capture_node_screenshot", object={"id": 1}),
        call(9, "inspect_node_visual", object={"id": 1}, sample={"x": 0.5, "y": 0.5})])
    visual_results = responses(node_visual)
    node_shot = success(visual_results[0])["data"]
    assert node_shot["content"][0]["type"] == "image" and node_shot["bounds"]["width"] > 0
    inspected = success(visual_results[1])["data"]
    assert inspected["displayColors"]["center"]["hex"].startswith("#") and inspected["source"]["available"]
    assert inspected["source"]["colors"]["dominant"]["hex"] == "#5A96DC"

    resources = run("resource_catalog_callback", [action(3, "ai-test-begin")] +
                    [call(frame, "search_resources", query="AI 测试资源", type="cc.SpriteFrame", limit=10)
                     for frame in (5, 12, 22, 35, 50)], frames=60)
    ready = [success(result)["data"] for result in responses(resources) if not result.get("data", {}).get("loading", True)]
    assert ready and any(item["uuid"] == RESOURCE_UUID for item in ready[-1]["items"]), ready

    # Type into the real multiline widget. Plain Enter inserts a newline; Ctrl+Enter
    # submits that exact multiline text even when ImGui deactivates the input item.
    keyboard_input = [action(3, "ai-config", provider=0, exe=str(OUT / "does-not-exist.exe"), model="fixture", ctrlEnter=True)] + \
        hover_click(7, "ai-input") + [action(10, "text", value="第一行修改标题")] + tabs.key(13, "enter") + \
        [action(17, "text", value="第二行调整字号")]
    newline = run("ai_enter_inserts_newline_without_sending", keyboard_input, frames=25)
    newline_messages = [message for history in newline["ai"]["histories"].values() for message in history]
    assert not newline_messages and not newline["ai"]["busy"] and not newline["dirty"]
    keyboard_sent = run("ai_ctrl_enter_sends_multiline_prompt", keyboard_input + [
        action(22, "key", key="ctrl", down=True)] + tabs.key(24, "enter") + [
        action(27, "key", key="ctrl", down=False)], frames=42)
    keyboard_messages = [message for history in keyboard_sent["ai"]["histories"].values() for message in history]
    assert not any(message["role"] == "你" for message in keyboard_messages), keyboard_messages
    assert "第一行修改标题\n第二行调整字号" in keyboard_sent["ai"]["drafts"].values(), keyboard_sent["ai"]
    assert any(message["role"] == "错误" and "找不到 CLI" in message["text"] for message in keyboard_messages), keyboard_messages
    assert not keyboard_sent["ai"]["busy"] and not keyboard_sent["dirty"]

    failed = run("missing_cli_keeps_document_editable", hover_click(3, "left-tab-ai") + [
        action(6, "ai-config", provider=0, exe=str(OUT / "does-not-exist.exe"), model="fixture"),
        action(8, "ai-prompt", text="只改选中标题"), action(10, "ai-start")], frames=28)
    assert not failed["ai"]["busy"] and not failed["dirty"]
    histories = [message for history in failed["ai"]["histories"].values() for message in history]
    assert any(message["role"] == "错误" for message in histories), histories
    completion_checks(run)
    lifecycle_checks(run)
    print("All AI panel GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
