"""AI conversation UX through real ImGui widgets and the production editor bridge.

CLI discovery is disabled and editing turns are simulated: no account, model call,
or project file write is required. IME cases inject the same message tracker used
by WndProc; they complement (and do not replace) a real Chinese IME smoke check.
"""
import argparse
import json
import os
from pathlib import Path

import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_experience"
action = panel.action
call = panel.call
edit = panel.edit


def states(report):
    return [event for event in report["events"] if event["op"] == "ai-test-state"]


def messages(report):
    return [message for history in report["ai"]["histories"].values() for message in history]


def draft(report, text):
    assert text in report["ai"]["drafts"].values(), report["ai"]["drafts"]


def keyboard_checks(run):
    config = [action(2, "ai-config", exe=str(OUT / "missing.exe"), ctrlEnter=False)]
    typed = config + hover_click(5, "ai-input") + [action(8, "text", value="第一行中文")]
    newline = run("shift_enter_newline", typed + [action(10, "key", key="shift", down=True)] +
                  tabs.key(11, "enter") + [action(13, "key", key="shift", down=False),
                  action(15, "text", value="第二行中文")])
    draft(newline, "第一行中文\n第二行中文")
    assert not messages(newline) and not newline["ai"]["busy"]

    sent = run("enter_send_failure_keeps_draft", typed + tabs.key(12, "enter"))
    draft(sent, "第一行中文")
    assert any(message["role"] == "错误" for message in messages(sent)), sent["ai"]
    assert not any(message["role"] == "你" for message in messages(sent)), sent["ai"]

    # Enter during pre-edit and Enter that ends pre-edit must never submit.
    composing = run("ime_preedit_enter_never_sends", typed + [
        action(10, "ai-test-ime", phase="start")] + tabs.key(12, "enter") + [
        action(15, "ai-test-state")])
    assert not messages(composing), composing["ai"]
    assert "第一行中文" in states(composing)[0]["draft"]
    committed = run("ime_commit_enter_never_sends", typed + [
        action(10, "ai-test-ime", phase="start"), action(12, "ai-test-ime", phase="enter_down"),
        action(12, "ai-test-ime", phase="end")] + tabs.key(12, "enter") + [
        action(14, "ai-test-ime", phase="enter_up")])
    assert not messages(committed), committed["ai"]
    # Cancelling composition and then losing focus clears state; the next deliberate
    # Enter follows the normal send path instead of leaving the composer unusable.
    recovered = run("ime_cancel_and_refocus_can_send", typed + [
        action(10, "ai-test-ime", phase="start"), action(11, "ai-test-ime", phase="end"),
        action(12, "ai-test-ime", phase="blur")] + hover_click(15, "ai-input") + tabs.key(19, "enter"))
    assert any(message["role"] == "错误" for message in messages(recovered)), recovered["ai"]


def copy_checks(run):
    text = "可以选择复制的中文回答\n第二行：字号 28，位置 (10, 20)。"
    seed = [action(2, "ai-config"), action(4, "ai-test-text", text=text)]
    probe = run("copy_controls", seed)
    bodies = sorted(key for key in probe["controls"] if key.startswith("ai-message:"))
    copies = sorted(key for key in probe["controls"] if key.startswith("ai-copy:"))
    assert bodies and copies, probe["controls"]
    selected = run("body_selection_ctrl_c", seed + hover_click(8, bodies[-1]) +
                   tabs.key(12, "ctrl+a") + tabs.key(16, "ctrl+c"))
    assert selected["clipboard"] == text, selected["clipboard"]
    copied = run("visible_message_copy", seed + hover_click(8, copies[-1]))
    assert copied["clipboard"] == text, copied["clipboard"]


def draft_and_mode_checks(run):
    seed = [action(2, "ai-config", mode=2, permission=2),
            action(4, "ai-prompt", text="正在执行的第一轮"), action(6, "ai-test-begin")]
    prepared = run("busy_composer_keeps_next_draft", seed + hover_click(10, "ai-input") + [
        action(13, "text", value="下一轮：把标题改成背包"), action(16, "ai-test-state")])
    assert prepared["ai"]["busy"]
    draft(prepared, "下一轮：把标题改成背包")
    assert [item["text"] for item in messages(prepared) if item["role"] == "你"] == ["正在执行的第一轮"]

    snapshot = run("next_mode_does_not_change_active_turn", seed + [
        action(9, "ai-config", mode=1, permission=0), action(11, "ai-test-state"),
        edit(14, "First turn may still edit"), action(17, "ai-test-complete"),
        action(20, "ai-prompt", text="下一轮只做计划"), action(22, "ai-test-begin"),
        edit(25, "Must not write"), action(28, "ai-test-state")])
    observed = states(snapshot)
    assert observed[0]["mode"] == 1 and observed[0]["permission"] == 0
    assert observed[0]["ai"]["activeMode"] == 2 and observed[0]["ai"]["activePermission"] == 2
    results = panel.responses(snapshot)
    assert results[0]["ok"] and not results[1]["ok"], results
    assert snapshot["document"][2]["_string"] == "First turn may still edit"

    for mode in (0, 1):
        readonly = run("readonly_mode_" + str(mode), [action(2, "ai-config", mode=mode, permission=2),
            action(4, "ai-test-begin"), edit(7, "Forbidden"),
            action(10, "ai-test-text", text="这是讨论或计划的完整回答。"),
            action(13, "ai-test-complete")])
        assert not panel.responses(readonly)[0]["ok"] and not readonly["dirty"]
        assert any(message["text"] == "这是讨论或计划的完整回答。" for message in messages(readonly))

    for allow in (False, True):
        approval = run("approve_edit_" + str(allow), [action(2, "ai-config", mode=2, permission=1),
            action(4, "ai-test-begin"), edit(7, "Approved change"), action(10, "ai-test-state"),
            action(13, "ai-approve", allow=allow), action(16, "ai-test-state")])
        assert not states(approval)[0]["dirty"]
        assert approval["dirty"] == allow
        assert approval["document"][2]["_string"] == ("Approved change" if allow else "Original")


def layout_checks(run):
    long_text = "这是一段用来验证自动换行和输入框高度的长中文需求。" * 24
    for scale in (1, 1.5, 2):
        short = run("short_composer_" + str(scale), [action(2, "ai-config"),
                    action(4, "ai-prompt", text="短需求"), action(8, "ai-test-state")], scale=scale)
        long = run("wrapped_composer_" + str(scale), [action(2, "ai-config"),
                   action(4, "ai-prompt", text=long_text), action(8, "ai-test-state")], scale=scale)
        draft(long, long_text)
        small = short["controls"]["ai-input"]
        large = long["controls"]["ai-input"]
        assert large[3] - large[1] > small[3] - small[1], (scale, small, large)
        for name in ("ai-input", "ai-send", "ai-mode", "ai-permission", "ai-model"):
            rect = long["controls"][name]
            panel_rect = long["controls"]["list-panel"]
            assert panel_rect[0] <= rect[0] < rect[2] <= panel_rect[2] + 1, (scale, name, rect)
            assert panel_rect[1] <= rect[1] < rect[3] <= panel_rect[3] + 1, (scale, name, rect)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/prefab_gui_imgui.exe")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "node_bridge")
    panel.PREFABS = OUT / "中文 AI 工程/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    tabs.OUT = OUT
    tabs.reset_files = panel.reset_files

    def run(name, actions=(), **kwargs):
        result = tabs.run(args.exe, name, actions, frames=kwargs.pop("frames", 44),
                          root=panel.PREFABS, source=panel.WORKING, **kwargs)
        assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture(), name
        return result

    keyboard_checks(run)
    copy_checks(run)
    draft_and_mode_checks(run)
    layout_checks(run)
    print("All AI conversation experience checks passed.", flush=True)


if __name__ == "__main__":
    main()
