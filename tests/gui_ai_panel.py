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

from PIL import Image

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
    image = PREFABS.parent / "Texture/AI 测试资源.png"
    image.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", (8, 8), (90, 150, 220, 255)).save(image)
    image.with_suffix(".png.meta").write_text(json.dumps({
        "uuid": "81000000-0000-4000-8000-000000000000", "type": "sprite", "subMetas": {
            "AI 测试资源": {"uuid": RESOURCE_UUID, "trimType": "auto", "rawWidth": 8, "rawHeight": 8,
                            "width": 8, "height": 8, "offsetX": 0, "offsetY": 0}
        }
    }, ensure_ascii=False), encoding="utf-8")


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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/prefab_gui_imgui.exe")
    args = parser.parse_args()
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

    for scale in (1, 1.5):
        panel = run("left_ai_tab_" + str(scale), hover_click(4, "left-tab-ai"), scale=scale)
        assert tabs.pages(panel)[1]["ai_panel_selected"]
        assert all(name in panel["controls"] for name in (
            "left-tab-prefabs", "left-tab-ai", "ai-provider", "ai-model", "ai-history", "ai-input", "ai-send"))
        assert not panel["ai"]["busy"]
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
        assert [node["id"] for node in context["selectedNodes"]] == [6, 16]
        assert Path(context["cwd"]) == PREFABS.resolve()
    assert selected["nodeTree"]["selectedNodes"] == [8]
    assert selected["ai"]["busy"] and Path(selected["ai"]["target"]) == WORKING.resolve()

    # Real keyboard and inspector controls cannot alter the document while AI owns it.
    locked = run("manual_save_undo_and_inputs_blocked", [action(3, "ai-test-begin"), edit(5, "AI owns document"),
        action(8, "save"), action(10, "undo"), action(12, "redo")] + tabs.key(15, "ctrl+s") +
        tabs.key(18, "ctrl+z") + text_edit(22, "1:/_contentSize/width", "999") + hover_click(32, "back") +
        hover_click(38, "node-arrow:1") + choose(44, 8) + tabs.key(49, "del") + tabs.key(53, "ctrl+d") + tabs.key(57, "ctrl+x"), frames=66)
    assert locked["ai"]["busy"] and locked["dirty"] and locked["canUndo"]
    assert locked["document"][2]["_string"] == "AI owns document"
    assert locked["document"][1]["_contentSize"]["width"] == 320
    assert len(locked["document"]) == len(fixture()) and locked["document"][8] == fixture()[8]
    assert not locked["drafts"]
    assert locked["imageHash"] != baseline["imageHash"]

    shared_actions = [action(2, "new-tab", path=str(WORKING)), action(4, "new-tab", path=str(OTHER)),
        action(6, "activate-tab", tab=1), action(8, "ai-test-begin"), edit(10, "AI shared"),
        action(13, "activate-tab", tab=2), action(15, "undo"), action(17, "save"),
        action(19, "activate-tab", tab=3), call(21, "get_context"), edit(23, "Still original target"),
        action(26, "set", id=2, path="/_string", value="Independent manual edit"), action(28, "save")]
    shared = run("shared_document_lock_and_target_binding", shared_actions, frames=40)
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

    resources = run("resource_catalog_callback", [action(3, "ai-test-begin")] +
                    [call(frame, "search_resources", query="AI 测试资源", type="cc.SpriteFrame", limit=10)
                     for frame in (5, 12, 22, 35, 50)], frames=60)
    ready = [success(result)["data"] for result in responses(resources) if not result.get("data", {}).get("loading", True)]
    assert ready and any(item["uuid"] == RESOURCE_UUID for item in ready[-1]["items"]), ready

    failed = run("missing_cli_keeps_document_editable", hover_click(3, "left-tab-ai") + [
        action(6, "ai-config", provider=0, exe=str(OUT / "does-not-exist.exe"), model="fixture"),
        action(8, "ai-prompt", text="只改选中标题"), action(10, "ai-start")], frames=28)
    assert not failed["ai"]["busy"] and not failed["dirty"]
    histories = [message for history in failed["ai"]["histories"].values() for message in history]
    assert any(message["role"] == "错误" for message in histories), histories
    print("All AI panel GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
