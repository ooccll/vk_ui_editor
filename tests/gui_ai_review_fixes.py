"""Regression for document isolation, failed image drafts and committed change review.

Uses isolated Prefabs and the production command/controller paths, without a CLI.
"""
import argparse
import json
import os
from pathlib import Path

import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_review_fixes"
action = panel.action
call = panel.call


def messages(report):
    return [m for history in report["ai"]["histories"].values() for m in history]


def documents(report):
    return [d for m in messages(report) for d in m["documents"]]


def attachments(report):
    return [a for items in report["ai"]["attachments"].values() for a in items]


def targeted(frame, tool, tab=2, **kwargs):
    result = call(frame, tool, **kwargs)
    result["documentTab"] = tab
    return result


def shifted_fixture():
    def shift(value):
        if isinstance(value, dict):
            return {k: (v + 30 if k == "__id__" and v > 0 else shift(v)) for k, v in value.items()}
        if isinstance(value, list):
            return [shift(v) for v in value]
        return value
    original = panel.fixture()
    return [shift(original[0])] + [None] * 30 + [shift(v) for v in original[1:]]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "node_bridge")
    panel.OUT = tabs.OUT = OUT
    panel.PREFABS = OUT / "中文 AI 工程/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    tabs.reset_files = panel.reset_files

    def run(name, actions, frames=48):
        result = tabs.run(args.exe, name, actions, frames=frames, root=panel.PREFABS, source=panel.WORKING)
        assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture(), name
        return result

    # Bound documents and pre-existing dirty state do not imply AI changes.
    no_edit_turn = [action(2, "ai-config"), action(4, "ai-test-begin")]
    for name, before, during, end in [
        ("no_changes", [], [], [action(8, "ai-test-complete")]),
        ("finish_without_changes", [], [], [call(8, "finish_editing"), action(10, "ai-test-complete")]),
        ("stop_without_changes", [], [], [action(8, "ai-test-end")]),
        ("prior_dirty_without_ai_changes", [action(1, "set", id=1, path="/_name", value="手工未保存")], [], [action(8, "ai-test-complete")]),
        ("no_op_without_changes", [], [panel.edit(6, "Original")], [action(8, "ai-test-complete")]),
    ]:
        result = run(name, before + no_edit_turn + during + end)
        assert not any(key.startswith("ai-changes:") for key in result["controls"]), name
        assert documents(result) and all(not doc["batches"] for doc in documents(result)), name
        assert documents(result)[0]["dirty"] == bool(before), name
        assert any("本轮未产生修改" in m["text"] for m in messages(result)), name

    history = run("changed_history_then_no_changes", no_edit_turn + [panel.edit(6, "历史修改"),
        action(8, "ai-test-complete"), action(12, "ai-test-begin"), action(16, "ai-test-complete")])
    completed = [m for m in messages(history) if m["role"] == "完成"]
    assert len(completed) == 2
    assert "ai-changes:" + str(completed[0]["id"]) in history["controls"]
    assert "ai-changes:" + str(completed[1]["id"]) not in history["controls"]
    assert completed[0]["documents"][0]["batches"] and not completed[1]["documents"][0]["batches"]

    old_image = panel.PREFABS.parent / "Texture/AI 测试资源.png"
    new_image = OUT / "AI 大参考图.png"
    seed = [action(2, "ai-config"), action(5, "drop-files", target="ai-input", paths=[str(old_image)]),
            action(7, "ai-prompt", text="原始需求"), action(9, "ai-test-begin")]
    for text in ("", "下一轮文字"):
        result = run("preserve_new_image_" + ("only" if not text else "and_text"), seed + [
            action(12, "drop-files", target="ai-input", paths=[str(new_image)]),
            action(14, "ai-prompt", text=text), action(16, "ai-test-complete", success=False),
            action(19, "ai-test-restore", messageId=2)])
        assert [a["name"] for a in attachments(result)] == [new_image.name]
        assert text in result["ai"]["drafts"].values()
        recovery = next(m for m in messages(result) if m["canRestore"])
        assert recovery["restoreText"] == "原始需求" and recovery["restoreAttachments"][0]["bytes"] > 0
        assert next(e for e in result["events"] if e["op"] == "ai-test-restore")["restored"] is False

    restored = run("restore_original_image_snapshot", seed + [
        action(11, "external-write", path=str(old_image), document={"replaced": True}),
        action(12, "ai-test-complete", success=False)] + hover_click(18, "ai-attachment:1"))
    assert "原始需求" in restored["ai"]["drafts"].values()
    assert attachments(restored)[0]["name"] == old_image.name
    assert attachments(restored)[0]["bytes"] > 0 and attachments(restored)[0]["thumbnail"]
    assert restored["ai"]["attachmentPreviewLoaded"]

    recovery = run("restore_old_failure_after_later_turn", seed + [
        action(12, "ai-prompt", text="下一轮"), action(14, "ai-test-complete", success=False),
        action(17, "ai-test-begin"), action(19, "ai-test-complete"),
        action(22, "ai-test-restore", messageId=2)])
    assert "原始需求" in recovery["ai"]["drafts"].values()
    assert attachments(recovery)[0]["name"] == old_image.name and attachments(recovery)[0]["bytes"] > 0

    # A genuinely different root/id layout exposes accidental use of the first document.
    background = [action(2, "external-write", path=str(panel.OTHER), document=shifted_fixture()),
        action(4, "ai-config"), action(6, "ai-test-begin")]
    background += [call(f, "search_resources", query="Other", type="cc.Prefab") for f in (10, 22, 34)]
    background += [call(46, "open_document", path=str(panel.OTHER)),
        call(66, "wait_document", requestId="open:" + panel.workspace_key(panel.OTHER)),
        call(84, "wait_document", requestId="open:" + panel.workspace_key(panel.OTHER)),
        action(90, "activate-tab", tab=2), action(93, "inspect", id=46)]
    edit_second = targeted(96, "apply_operations", operations=[{
        "op": "set_property", "object": {"id": 32}, "path": "/_string", "value": "只修改第二份"}])
    isolated = run("secondary_selection_isolation", background + [edit_second], frames=110)
    assert isolated["selected"] == 46 and isolated["nodeTree"]["selectedNodes"] == [46]

    shared_edit = dict(edit_second, frame=104)
    shared = run("secondary_shared_views_keep_own_selection", background + [
        action(96, "new-tab", path=str(panel.OTHER)), action(100, "inspect", id=38), shared_edit], frames=118)
    views = tabs.pages(shared)
    assert views[2]["selected"] == 46 and views[3]["selected"] == 38
    assert views[2]["document"][32]["_string"] == views[3]["document"][32]["_string"] == "只修改第二份"

    same_ids = [dict(a) for a in background if a["op"] != "external-write"]
    same_ids[-1]["id"] = 8
    hidden = run("primary_deletion_preserves_secondary_hidden_state", same_ids +
        hover_click(96, "back") + hover_click(102, "visibility:8") + [
            targeted(108, "apply_operations", tab=1, operations=[{"op": "delete_node", "node": {"id": 8}}])], frames=120)
    assert 8 in tabs.pages(hidden)[2]["hidden"] and tabs.pages(hidden)[2]["document"][8] is not None
    assert tabs.pages(hidden)[1]["document"][8] is None

    # Deleting the selected node must fall back to the SECOND document's root.
    deleted = run("secondary_deleted_selection_uses_own_root", background + [targeted(96, "apply_operations", operations=[
        {"op": "delete_node", "node": {"id": 46}}])], frames=110)
    assert deleted["selected"] == 31 and deleted["document"][46] is None

    finish = [targeted(100, "finish_editing"), targeted(103, "finish_editing", tab=1),
              action(106, "ai-test-complete"), action(109, "activate-tab", tab=1)]
    reviewed = run("secondary_only_summary_and_locate", background + [edit_second] + finish + [
        action(113, "ai-test-locate-change", documentName="Other.prefab", property="/_string")], frames=123)
    docs = documents(reviewed)
    first = next(d for d in docs if d["name"].endswith("Working.prefab"))
    second = next(d for d in docs if d["name"].endswith("Other.prefab"))
    assert not first["dirty"] and not first["batches"]
    assert second["dirty"] and len(second["batches"]) == 1
    changes = second["batches"][0]["changes"]
    assert any(c.get("property") == "/_string" and c["before"] == "Original" and c["after"] == "只修改第二份" for c in changes)
    assert reviewed["activeWorkspace"] == 2 and reviewed["selected"] == 31

    closed = run("history_rejects_closed_secondary_document", background + [edit_second] + finish + [
        action(113, "close-tab", tab=2)] + hover_click(116, "confirm-discard") + [
        action(121, "ai-test-locate-change", documentName="Other.prefab", property="/_string")], frames=131)
    assert "文档已关闭" in next(e for e in closed["events"] if e["op"] == "ai-test-locate-change")["locateError"]

    prior_dirty = run("untouched_primary_dirty_in_multi_document_summary", [
        action(1, "set", id=1, path="/_name", value="此前未保存")] + background + [edit_second] + finish, frames=121)
    primary_result = next(d for d in documents(prior_dirty) if d["name"].endswith("Working.prefab"))
    assert primary_result["dirty"] and not primary_result["batches"]

    detail_ui = run("expand_changes_and_click_node", [action(2, "ai-config"), action(4, "ai-test-begin"),
        call(6, "apply_operations", operations=[{"op": "set_property", "object": {"id": 8}, "path": "/_name", "value": "查看改动"}]),
        action(8, "ai-test-complete")] + hover_click(12, "ai-changes:2") +
        hover_click(18, "ai-change-locate:2:0:0"))
    assert detail_ui["selected"] == 8

    # Completed history survives command reset; a replaced token is never navigated to.
    reused = run("historical_change_rejects_reused_node_id", [action(2, "ai-config"), action(4, "ai-test-begin"),
        call(6, "apply_operations", operations=[{"op": "set_property", "object": {"id": 8}, "path": "/_name", "value": "旧对象"}]),
        action(8, "ai-test-complete"), action(10, "ai-test-begin"),
        call(12, "apply_operations", operations=[{"op": "delete_node", "node": {"id": 8}},
            {"op": "create_node", "parent": {"id": 1}, "name": "新对象"}]),
        action(14, "ai-test-complete"), action(17, "ai-test-locate-change", property="/_name")])
    locate = next(e for e in reused["events"] if e["op"] == "ai-test-locate-change")
    assert locate["locateError"] == "对象已删除或替换"
    assert len(documents(reused)) == 2

    stopped = run("stopped_turn_keeps_details_and_prior_dirty_state", [action(2, "set", id=1, path="/_name", value="手工未保存"),
        action(4, "ai-config"), action(6, "ai-test-begin"), panel.edit(8, "部分完成"), action(10, "ai-test-end")])
    assert documents(stopped)[0]["dirty"] and documents(stopped)[0]["batches"]
    assert not any(c.get("property") == "/_name" for b in documents(stopped)[0]["batches"] for c in b["changes"])
    print("All AI review fixes checks passed.", flush=True)


if __name__ == "__main__":
    main()
