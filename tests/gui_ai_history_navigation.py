"""Real ImGui scrolling/selection regression for the AI 'back to latest' row."""
import argparse
import json
import os
from pathlib import Path

import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_ai_text_selection import drag, seed_messages
from gui_inspector_edit import wheel
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_history_navigation"
action = panel.action


def states(report):
    return [e for e in report["events"] if e["op"] == "ai-test-state"]


def latest(report, visible):
    assert ("ai-back-to-latest" in report["controls"]) == visible


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--only", help="Run case names containing this text")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")
    panel.PREFABS = OUT / "中文工程/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    tabs.OUT = OUT
    tabs.reset_files = panel.reset_files
    count = 0

    def run(name, steps, check, required=False, **kwargs):
        nonlocal count
        if args.only and args.only not in name and not required:
            return None
        try:
            result = tabs.run(args.exe, name, steps, root=panel.PREFABS, source=panel.WORKING,
                              frames=kwargs.pop("frames", 42), **kwargs)
        except AssertionError:
            path = OUT / (name + ".json")
            if path.exists():
                errors = [e["error"] for e in json.loads(path.read_text(encoding="utf-8"))["events"] if e["error"]]
                if errors:
                    raise AssertionError((name, errors)) from None
            raise
        assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture(), name
        check(result)
        count += 1
        return result

    text = "已经完整显示的中文回答\n第二行。"
    short = seed_messages([("AI", text)])
    baseline = {}
    for scale in (1, 1.5, 2):
        def click_check(report):
            latest(report, False)
            state = states(report)[0]
            assert state["aiTextFocused"] and not state["aiHistoryFollow"]
            assert not state["aiHistoryDeferredText"] and state["aiHistoryScrollMaxY"] == 0
        result = run("short_click_" + str(scale), short + hover_click(9, "ai-message:1") +
            [action(16, "ai-test-state")], click_check, scale=scale)
        if result:
            baseline[scale] = result["controls"]

        def drag_check(report):
            latest(report, False)
            assert report["clipboard"] == text, repr(report["clipboard"])
        run("short_selection_" + str(scale), short + drag(9, "ai-message:1", "ai-message:1") +
            tabs.key(18, "ctrl+c"), drag_check, scale=scale)

    run("visible_new_message_during_selection", short + drag(9, "ai-message:1", "ai-message:1") + [
        action(17, "ai-test-text", role="操作", text="读取节点：完成"), action(23, "ai-test-state")],
        lambda r: latest(r, False))

    delta = "\n这段新文字在选区失焦前暂缓显示。"
    frozen = short + drag(9, "ai-message:1", "ai-message:1") + [
        action(17, "ai-test-text", text=delta, delta=True)]
    def frozen_check(report):
        latest(report, True)
        assert states(report)[0]["aiHistoryDeferredText"]
        assert report["clipboard"] == text, repr(report["clipboard"])
        if 1 in baseline:
            assert report["controls"]["ai-composer"] == baseline[1]["ai-composer"]
            before, after = baseline[1]["ai-latest-navigation"], report["controls"]["ai-latest-navigation"]
            assert (before[1], before[3]) == (after[1], after[3])
    run("deferred_text_shows_button", frozen + [action(22, "ai-test-state")] + tabs.key(25, "ctrl+c"), frozen_check)

    def resumed_check(report):
        latest(report, False)
        state = states(report)[-1]
        assert not state["aiHistoryDeferredText"] and state["aiHistoryFollow"]
    def flushed_check(report):
        resumed_check(report)
        assert report["clipboard"] == text + delta, repr(report["clipboard"])
    run("latest_button_flushes_text", frozen + hover_click(23, "ai-back-to-latest") + [action(30, "ai-test-state")] +
        hover_click(32, "ai-message:1") + tabs.key(36, "ctrl+a") + tabs.key(40, "ctrl+c"), flushed_check, frames=46)
    run("blur_clears_old_unread_state", frozen + hover_click(23, "ai-input") + [action(30, "ai-test-state")], resumed_check)

    history = "\n".join(f"历史消息第 {i:03d} 行" for i in range(100))
    long_seed = seed_messages([("AI", history)])
    def auto_check(report):
        latest(report, False)
        assert all(not s["aiBackToLatestVisible"] for s in states(report))
        last = states(report)[-1]
        assert last["aiHistoryScrollY"] >= last["aiHistoryScrollMaxY"] - 2
    run("auto_follow_does_not_flash", long_seed + [action(i, "ai-test-state") for i in (5, 6, 7, 12)], auto_check)

    up = long_seed + wheel(11, "ai-history", 100) + [action(16, "ai-test-state")]
    def up_check(report):
        latest(report, True)
        assert not states(report)[0]["aiHistoryFollow"]
    run("wheel_up_shows_button", up, up_check)
    for scale in (1, 1.5, 2):
        run("wheel_bottom_hides_button_" + str(scale), up + wheel(20, "ai-history", -100) + [
            action(27, "ai-test-state")], resumed_check, scale=scale)
    run("long_latest_button_hides_after_jump", up + hover_click(21, "ai-back-to-latest") + [
        action(29, "ai-test-state")], resumed_check)

    # The standard ImGui scrollbar sits on the history window's right edge.
    # Drag its thumb both ways using real pointer events, without a wheel event.
    if not args.only or any(args.only in name for name in ("scrollbar_geometry", "scrollbar_bottom_hides_button")):
        probe = run("scrollbar_geometry", long_seed, lambda r: latest(r, False), required=True)
        rect = probe["controls"]["ai-history"]
        x, top, bottom = rect[2] - 6, rect[1] + 12, rect[3] - 12
        def scrollbar_check(report):
            first, last = states(report)
            assert first["aiBackToLatestVisible"] and not first["aiHistoryFollow"]
            assert first["aiHistoryScrollY"] < first["aiHistoryScrollMaxY"] - 2
            assert not last["aiBackToLatestVisible"] and last["aiHistoryFollow"]
            latest(report, False)
        run("scrollbar_bottom_hides_button", long_seed + [
            action(10, "pointer", x=x, y=bottom), action(11, "pointer", x=x, y=bottom, down=True),
            action(13, "pointer", x=x, y=top), action(15, "pointer", x=x, y=top, down=False), action(19, "ai-test-state"),
            action(22, "pointer", x=x, y=top, down=True), action(24, "pointer", x=x, y=bottom),
            action(26, "pointer", x=x, y=bottom, down=False), action(32, "ai-test-state")], scrollbar_check)

    wrapped = seed_messages([("AI", "宽度变化时重新计算聊天末尾。" * 55)])
    def resize_check(report):
        before, wide, narrow = states(report)
        assert before["aiBackToLatestVisible"]
        assert not wide["aiBackToLatestVisible"] and wide["aiHistoryScrollMaxY"] == 0
        assert not narrow["aiBackToLatestVisible"] and narrow["aiHistoryFollow"]
        assert narrow["aiHistoryScrollY"] >= narrow["aiHistoryScrollMaxY"] - 2
        latest(report, False)
    run("panel_resize_recomputes_bottom", [action(1, "list-panel", width=240)] + wrapped +
        wheel(11, "ai-history", 100) + [action(16, "ai-test-state"), action(19, "list-panel", width=900),
        action(25, "ai-test-state"), action(28, "list-panel", width=240), action(36, "ai-test-state")], resize_check)
    run("viewport_resize_recomputes_bottom", [action(1, "viewport-size", width=1280, height=600)] +
        seed_messages([("AI", "\n".join(f"窗口尺寸测试 {i}" for i in range(20)))]) +
        wheel(11, "ai-history", 100) + [action(16, "ai-test-state"),
        action(19, "viewport-size", width=1280, height=1100), action(25, "ai-test-state"),
        action(28, "viewport-size", width=1280, height=600), action(36, "ai-test-state")], resize_check)
    print(f"All {count} AI history navigation checks passed.", flush=True)


if __name__ == "__main__":
    main()
