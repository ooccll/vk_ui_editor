"""Automatic context switches through real ImGui input and production send assembly."""
import argparse
import json
import os
from pathlib import Path

import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_list_view import hover_click
from gui_node_multiselect import choose

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_context_chips"
action = panel.action


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--case", default="")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "node_bridge")
    panel.OUT = tabs.OUT = OUT
    panel.PREFABS = OUT / "project/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    tabs.reset_files = panel.reset_files
    setup = [action(1, "list-panel", width=500), action(2, "ai-config")]
    count = 0

    def run(name, actions, verify, scale=1):
        nonlocal count
        if args.case and args.case not in name:
            return
        r = tabs.run(args.exe, name, actions, frames=max(44, max(a["frame"] for a in actions) + 8),
                     scale=scale, root=panel.PREFABS, source=panel.WORKING)
        verify(r)
        assert all(e["started"] for e in r["events"] if e["op"] == "ai-test-begin")
        assert not r["ai"]["attachmentPreviewOpen"]
        assert not r["sfxEngines"]
        assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture()
        count += 1

    def events(r):
        return [e for e in r["events"] if e["op"] == "ai-test-state"]

    def switches(r):
        return list(r["ai"]["autoContext"].values())

    def toggle(frame, which):
        return hover_click(frame, f"ai-context-{which}-toggle")

    for prefab, selection in ((True, True), (True, False), (False, True), (False, False)):
        actions = setup + ([] if prefab else toggle(5, "prefab")) + ([] if selection else toggle(10, "selection"))
        actions += [action(18, "ai-test-begin"), panel.call(20, "get_context"), action(22, "ai-test-complete")]

        def verify(r):
            ctx = r["ai"]["sentInitialContext"]
            assert switches(r) == [{"prefab": prefab, "selection": selection}]
            if prefab:
                assert "path" in ctx and "root" in ctx and "boundScripts" in ctx
                assert ("selectedNodes" in ctx) == selection
            elif selection:
                assert set(ctx) == {"ok", "documentId", "revision", "turnId", "selectedNodes"}
            else:
                assert ctx is None and "当前自动附加上下文：" not in r["ai"]["sentInstructions"]
            if selection:
                assert [n["id"] for n in ctx["selectedNodes"]] == [1]
            explicit = [e["result"] for e in r["events"] if e["op"] == "ai-test-call"][0]
            assert explicit["ok"] and explicit["path"] and explicit["selectedNodes"], "switches must not restrict tool reads"
            assert "本轮需求已附最新上下文" not in r["ai"]["sentInstructions"]
        run(f"send_{int(prefab)}_{int(selection)}", actions, verify)

    def restored(r):
        assert switches(r) == [{"prefab": True, "selection": True}]
        assert r["ai"]["sentInitialContext"]["selectedNodes"]
    run("toggle_twice_restores", setup + toggle(5, "prefab") + toggle(10, "prefab") +
        toggle(15, "selection") + toggle(20, "selection") + [action(25, "ai-test-begin")], restored)

    def frozen(r):
        first, after, second = [e["ai"]["sentInitialContext"] for e in events(r)]
        assert first == after and first["selectedNodes"][0]["id"] == 1
        assert second is None and switches(r) == [{"prefab": False, "selection": False}]
    run("running_turn_frozen_next_turn_omits", setup + [action(4, "ai-test-begin"), action(6, "ai-test-state")] +
        toggle(9, "prefab") + toggle(14, "selection") + [action(18, "inspect", id=6), action(20, "ai-test-state"),
        action(22, "ai-test-complete"), action(26, "ai-test-begin"), action(28, "ai-test-state")], frozen)

    def selection_change(r):
        ctx = r["ai"]["sentInitialContext"]
        assert switches(r) == [{"prefab": True, "selection": False}]
        assert "selectedNodes" not in ctx and r["selected"] == 6
        assert "ai-context-selection-toggle" in r["controls"]
    run("selection_change_keeps_switch", setup + toggle(5, "selection") +
        [action(9, "inspect", id=6), action(13, "ai-test-begin")], selection_change)

    def new_chat(r):
        states = events(r)
        old_key, new_key = states[0]["currentConversation"], states[1]["currentConversation"]
        assert old_key != new_key
        assert r["ai"]["autoContext"][old_key] == {"prefab": False, "selection": False}
        assert r["ai"]["autoContext"][new_key] == {"prefab": True, "selection": True}
        assert r["ai"]["sentInitialContext"]["selectedNodes"]
    run("new_conversation_defaults", setup + toggle(5, "prefab") + toggle(10, "selection") +
        [action(14, "ai-test-state"), action(16, "ai-new-chat"), action(19, "ai-test-state"), action(22, "ai-test-begin")], new_chat)

    original_key = panel.WORKING.resolve().as_posix().lower() + "|0|" + panel.PREFABS.resolve().as_posix().lower() + "||chat=1"
    def returned(r):
        assert r["ai"]["autoContext"][original_key] == {"prefab": False, "selection": False}
        assert r["ai"]["sentInitialContext"] is None
    run("persistence_return_to_conversation", setup + toggle(5, "prefab") + toggle(10, "selection") +
        [action(14, "ai-new-chat"), action(18, "ai-select-chat", key=original_key), action(22, "ai-test-begin")], returned)
    run("persistence_return_to_workspace", setup + toggle(5, "prefab") + toggle(10, "selection") +
        [action(14, "new-tab", path=str(panel.OTHER)), action(18, "ai-config"), action(22, "activate-tab", tab=1),
         action(26, "ai-test-begin")], returned)
    run("persistence_selection_returns", setup + toggle(5, "selection") +
        [action(9, "ai-test-clear-selection"), action(12, "inspect", id=6), action(16, "ai-test-begin")], selection_change)

    def selection_absent(r):
        assert "ai-context-selection" not in r["controls"] and "ai-context-prefab" in r["controls"]
        assert r["ai"]["sentInitialContext"]["selectedNodes"] == []
    run("no_selection", setup + [action(5, "ai-test-clear-selection"), action(8, "ai-test-begin")], selection_absent)

    def no_document(r):
        assert "ai-context-selection" not in r["controls"] and "ai-context-prefab" not in r["controls"]
        assert "ai-auto-context" not in r["controls"]
        assert r["ai"]["sentInitialContext"] is None
    run("no_document", setup + [action(5, "new-tab"), action(9, "ai-config"), action(13, "ai-test-begin")], no_document)

    def multi(r):
        assert [n["id"] for n in r["ai"]["sentInitialContext"]["selectedNodes"]] == [6, 16]
        assert len([k for k in r["controls"] if k == "ai-context-selection"]) == 1
    run("multiselection_group", setup + hover_click(4, "back") + hover_click(9, "node-arrow:1") +
        choose(14, 6) + choose(20, 16, "ctrl") + [action(25, "ai-test-begin")], multi)

    for scale in (1, 1.5, 2):
        def layout(r):
            c = r["controls"]; row = c["ai-auto-context"]
            prefab, node = c["ai-context-prefab"], c["ai-context-selection"]
            assert prefab[1] == node[1] and abs(prefab[3] - prefab[1] - 28 * scale) <= 1
            assert prefab[2] <= c["ai-context-prefab-toggle"][0] < node[0]
            assert c["ai-context-selection-toggle"][2] <= row[2]
            assert row[3] < c["ai-composer"][1] <= c["ai-input"][1]
            assert c["ai-send"][3] <= c["ai-composer"][3] and "ai-attachments" not in c
            assert c["ai-context-prefab-toggle"][2] - prefab[0] <= 160 * scale
        run(f"layout_{scale}", [action(1, "list-panel", width=500 * scale), action(2, "ai-config")] +
            toggle(5, "selection") + [action(10, "hover", target="ai-context-prefab-toggle")], layout, scale)
    print(f"All {count} automatic context checks passed.", flush=True)


if __name__ == "__main__":
    main()
