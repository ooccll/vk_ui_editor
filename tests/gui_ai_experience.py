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


def model_menu_checks(run):
    models = lambda provider: [{"id": f"test-{provider}", "label": f"Model {provider}",
                                "efforts": ["low", "high"], "defaultEffort": "low"}]
    # Other conversations are first created by actual radio-button clicks,
    # including their autofocus request; model discovery is then simulated.
    seed = [action(2, "ai-config", provider=0, models=models(0), model="", effort="")]
    steps = seed + [action(4, "ai-prompt", text="kscc 草稿")] + hover_click(7, "ai-model")
    steps += [action(10, "ai-test-state")]
    for frame, provider in ((13, 1), (29, 2), (45, 0)):
        steps += hover_click(frame, f"ai-provider:{provider}")
        steps += [action(frame + 3, "ai-config", models=models(provider))]
        steps += [action(frame + 4, "ai-test-state")]
        steps += hover_click(frame + 6, f"ai-model-option:test-{provider}")
        steps += hover_click(frame + 10, "ai-effort-option:high")
        steps += [action(frame + 13, "ai-test-state")]
    # Return to the existing Codex conversation and retain its independent settings.
    steps += hover_click(61, "ai-provider:1") + [action(65, "ai-test-state")]
    steps += [action(67, "ai-prompt", text="Codex 草稿")]
    steps += hover_click(70, "ai-provider:0") + [action(74, "ai-test-state")]
    steps += hover_click(77, "ai-provider:0") + [action(81, "ai-test-state")]
    opened = run("model_menu_provider_switch_stays_open", steps, frames=86)
    observed = states(opened)
    assert all(item["modelMenuOpen"] for item in observed), observed
    for index, provider in enumerate((1, 2, 0)):
        switched, selected = observed[1 + index * 2:3 + index * 2]
        assert switched["ai"]["provider"] == provider and switched["model"] == "", switched
        assert selected["model"] == f"test-{provider}" and selected["effort"] == "high", selected
    assert observed[7]["model"] == "test-1" and observed[7]["effort"] == "high"
    assert observed[8]["currentConversation"] == observed[0]["currentConversation"]
    assert observed[8]["draft"] == "kscc 草稿"
    draft(opened, "Codex 草稿")
    assert len(opened["ai"]["histories"]) == 3
    assert "ai-provider:1" in opened["controls"]

    for name, close in (("escape", tabs.key(84, "escape")),
                        ("outside", hover_click(84, "ai-history"))):
        closed = run("model_menu_close_" + name, steps + close + [
            action(89, "ai-test-state"), action(94, "ai-test-state")], frames=98)
        assert all(not item["modelMenuOpen"] for item in states(closed)[-2:])
        assert "ai-provider:1" not in closed["controls"]
    reopened = run("model_menu_can_open_again", steps + tabs.key(84, "escape") +
                   hover_click(90, "ai-model") + [action(95, "ai-test-state")], frames=99)
    assert states(reopened)[-1]["modelMenuOpen"]


def copy_checks(run):
    text = "可以选择复制的中文回答\n第二行：字号 28，位置 (10, 20)。"
    seed = [action(2, "ai-config"), action(4, "ai-test-text", text=text)]
    probe = run("copy_controls", seed)
    bodies = sorted(key for key in probe["controls"] if key.startswith("ai-message:"))
    copies = sorted(key for key in probe["controls"] if key.startswith("ai-copy:"))
    assert bodies and not copies, probe["controls"]
    selected = run("body_selection_ctrl_c", seed + hover_click(8, bodies[-1]) +
                   tabs.key(12, "ctrl+a") + tabs.key(16, "ctrl+c"))
    assert selected["clipboard"] == text, selected["clipboard"]

    empty_seed = [action(2, "ai-config"), action(4, "ai-test-text", text="\n\n")]
    empty = run("whitespace_chunk_has_no_empty_message", empty_seed)
    assert not any(key.startswith("ai-message:") for key in empty["controls"])
    continued = run("whitespace_chunk_then_answer", empty_seed + [
        action(8, "ai-test-text", text=text, delta=True)] + hover_click(12, "ai-message:1") +
        tabs.key(16, "ctrl+a") + tabs.key(20, "ctrl+c"))
    assert continued["clipboard"] == "\n\n" + text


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


def asynchronous_failure_checks(run):
    submitted = "检查连接失败后是否保留这次需求"
    seed = [action(2, "ai-config", mode=2, permission=2),
            action(4, "ai-prompt", text=submitted), action(6, "ai-test-begin")]
    restored = run("async_failure_restores_submitted_draft", seed + [
        action(10, "ai-test-complete", success=False), action(13, "ai-test-state")])
    assert not restored["ai"]["busy"] and not restored["dirty"]
    assert states(restored)[0]["draft"] == submitted
    assert [item["text"] for item in messages(restored) if item["role"] == "你"] == [submitted]

    next_draft = "这是我正在准备的下一条需求"
    preserved = run("async_failure_preserves_next_draft", seed + hover_click(9, "ai-input") + [
        action(12, "text", value=next_draft), action(16, "ai-test-complete", success=False),
        action(19, "ai-test-state")])
    assert not preserved["ai"]["busy"] and not preserved["dirty"]
    assert states(preserved)[0]["draft"] == next_draft
    assert [item["text"] for item in messages(preserved) if item["role"] == "你"] == [submitted]


def layout_checks(run):
    def docked(report, scale=1):
        assert "ai-send-hint" not in report["controls"]
        panel_rect = report["controls"]["list-panel"]
        composer = report["controls"]["ai-composer"]
        # Only the existing panel padding may remain below the composer.
        assert 0 <= panel_rect[3] - composer[3] <= 12 * scale, (panel_rect, composer)

    long_text = "这是一段用来验证自动换行和输入框高度的长中文需求。" * 24
    for scale in (1, 1.5, 2):
        short = run("short_composer_" + str(scale), [action(2, "ai-config"),
                    action(4, "ai-prompt", text="短需求"), action(8, "ai-test-state")], scale=scale)
        long = run("wrapped_composer_" + str(scale), [action(2, "ai-config"),
                   action(4, "ai-prompt", text=long_text), action(8, "ai-test-state")], scale=scale)
        draft(long, long_text)
        docked(short, scale)
        docked(long, scale)
        small = short["controls"]["ai-input"]
        large = long["controls"]["ai-input"]
        assert large[3] - large[1] > small[3] - small[1], (scale, small, large)
        for name in ("ai-input", "ai-send", "ai-mode", "ai-permission", "ai-model", "ai-composer"):
            rect = long["controls"][name]
            panel_rect = long["controls"]["list-panel"]
            assert panel_rect[0] <= rect[0] < rect[2] <= panel_rect[2] + 1, (scale, name, rect)
            assert panel_rect[1] <= rect[1] < rect[3] <= panel_rect[3] + 1, (scale, name, rect)
    # Requests below the shared list panel minimum are clamped by the production
    # layout; check the resulting visible panel rather than assuming the width.
    for width in (160, 240, 560):
        sized = run("composer_width_" + str(width), [action(2, "ai-config"),
                    action(3, "list-panel", width=width), action(5, "ai-prompt", text=long_text)])
        docked(sized)
        panel_rect = sized["controls"]["list-panel"]
        for name in ("ai-input", "ai-send", "ai-mode", "ai-permission", "ai-model", "ai-plus", "ai-composer"):
            rect = sized["controls"][name]
            assert panel_rect[0] <= rect[0] < rect[2] <= panel_rect[2] + 1, (width, name, rect)
            assert panel_rect[1] <= rect[1] < rect[3] <= panel_rect[3] + 1, (width, name, rect)


def history_plan_question_checks(run):
    seed = [action(2, "ai-config"), action(4, "ai-test-text", text="第一段对话的回答"),
            action(6, "ai-prompt", text="第一段未发送草稿"), action(8, "ai-test-state")]
    probe = run("history_first_conversation", seed)
    original = states(probe)[0]["currentConversation"]
    history = run("history_switch_keeps_both_drafts", seed + [action(10, "ai-new-chat"),
        action(12, "ai-test-text", text="第二段对话的回答"), action(14, "ai-prompt", text="第二段未发送草稿"),
        action(16, "ai-test-state"), action(18, "ai-select-chat", key=original), action(20, "ai-test-state")])
    observed = states(history)
    assert observed[1]["currentConversation"] != original
    assert observed[2]["currentConversation"] == original and observed[2]["draft"] == "第一段未发送草稿"
    draft(history, "第二段未发送草稿")
    assert len(history["ai"]["histories"]) == 2

    plan = "1. 将标题改成背包。\n2. 字号调整为 28。"
    planned = [action(2, "ai-config", mode=1, permission=0, exe=str(OUT / "missing.exe")),
               action(4, "ai-test-begin"), action(7, "ai-test-text", text=plan),
               action(10, "ai-test-complete"), action(12, "ai-test-state")]
    readonly = run("plan_button_respects_readonly", planned + hover_click(15, "ai-execute-plan") + [action(19, "ai-test-state")])
    assert states(readonly)[0]["plan"] == plan and states(readonly)[-1]["mode"] == 1
    assert not readonly["dirty"] and not readonly["ai"]["busy"]
    executed = run("plan_button_prepares_execution", planned + [action(14, "ai-config", permission=2)] +
                   hover_click(17, "ai-execute-plan") + [action(21, "ai-test-state")])
    assert states(executed)[-1]["mode"] == 2
    assert plan in states(executed)[-1]["draft"]
    assert any(message["role"] == "错误" for message in messages(executed))
    assert not executed["dirty"]

    question = run("question_answer_real_composer", [action(2, "ai-config", mode=1),
        action(4, "ai-test-begin"), call(7, "ask_user", question="标题要使用什么文字？", options=["背包", "仓库"]),
        action(10, "ai-test-state")] + hover_click(13, "ai-answer:answer") + [
        action(16, "text", value="使用背包" )] + hover_click(20, "ai-answer-submit") + [action(24, "ai-test-state")])
    assert states(question)[0]["ai"]["question"]
    assert not states(question)[-1]["ai"]["question"]
    assert any(message["role"] == "你" and message["text"] == "使用背包" for message in messages(question))
    assert not question["dirty"]


def skill_checks(run):
    directory = OUT / "中文技能目录"
    skill = directory / "标题调整/SKILL.md"
    skill.parent.mkdir(parents=True, exist_ok=True)
    skill.write_text("---\nname: 标题调整\ndescription: 检查标题文字和字号\n---\n请依据规则检查标题。\n", encoding="utf-8")
    (skill.parent / "rules.txt").write_text("标题字号使用 28。", encoding="utf-8")
    seed = [action(2, "ai-config", skillDirectories=[str(directory)])] + hover_click(5, "ai-plus")
    probe = run("skill_picker_lists_chinese_skill", seed)
    candidates = [key for key in probe["controls"] if key.startswith("ai-skill:") and "标题调整" in key]
    assert len(candidates) == 1, candidates
    chosen_path = candidates[0].removeprefix("ai-skill:")
    selected = run("skill_picker_select_and_use", seed + hover_click(10, candidates[0]) + tabs.key(14, "escape") + [
        action(17, "ai-test-state"), action(19, "ai-test-begin"), call(22, "get_context"),
        call(25, "read_skill_resource", skillPath=chosen_path, path="rules.txt"),
        call(28, "read_skill_resource", skillPath=chosen_path, path="../outside.txt"),
        action(31, "ai-config", skills=[]), call(34, "get_context")])
    assert chosen_path in states(selected)[0]["skills"]
    results = panel.responses(selected)
    assert results[0]["skills"][0]["name"] == "标题调整"
    assert results[1]["ok"] and results[1]["text"] == "标题字号使用 28。"
    assert not results[2]["ok"]
    assert results[3]["skills"] == results[0]["skills"], "Changing next-turn skills affected the active turn"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor.exe")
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
    model_menu_checks(run)
    copy_checks(run)
    draft_and_mode_checks(run)
    asynchronous_failure_checks(run)
    layout_checks(run)
    history_plan_question_checks(run)
    skill_checks(run)
    print("All AI conversation experience checks passed.", flush=True)


if __name__ == "__main__":
    main()
