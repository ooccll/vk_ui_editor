"""AI conversation UX through real ImGui widgets and the production editor bridge.

CLI discovery is disabled and editing turns are simulated: no account, model call,
or project file write is required. IME cases inject the same message tracker used
by WndProc; they complement (and do not replace) a real Chinese IME smoke check.
"""
import argparse
import json
import os
from pathlib import Path
from PIL import Image

import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_inspector_edit import wheel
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


def model_emoji_checks(run):
    label = "GPT-6.1 Terra \U0001fa990.5x"
    probe = "\U0001fa99模型GPT"
    models = [
        {"id": "gpt-6.1-sol", "label": "GPT-6.1-Sol"},
        {"id": "gpt-6.1-terra", "label": label,
         "efforts": ["low", "high"], "defaultEffort": "low"},
        {"id": "gpt-6-astra", "label": "GPT-6-Astra"},
    ]

    def check_color(name, report):
        # 检查真实截图中的金色像素，避免只有字形标记正确却被文字/选中颜色染色。
        rect = report["controls"]["ai-model-option:gpt-6.1-terra"]
        with Image.open(OUT / (name + ".png")) as image:
            row = image.convert("RGB").crop(tuple(round(value) for value in rect))
            gold = sum(r > 150 and r > g + 20 and g > b + 30 for r, g, b in row.getdata())
        assert gold >= 10, (name, "missing gold coin pixels", gold)

    for scale in (1, 1.5, 2):
        steps = [action(2, "ai-config", provider=1, models=models, model="", effort="")]
        steps += hover_click(7, "ai-model")
        for state, target in (("unselected", "ai-model-default"), ("hovered", "ai-model-option:gpt-6.1-terra")):
            name = f"model_emoji_{scale}_{state}"
            report = run(name, steps + [action(12, "hover", target=target), action(16, "ai-test-state")],
                         scale=scale, frames=22)
            assert states(report)[0]["model"] == ""
            check_color(name, report)
        steps += hover_click(12, "ai-model-option:gpt-6.1-terra")
        steps += [action(16, "ai-test-state", fontProbe=probe)]
        steps += hover_click(20, "ai-effort-option:high")
        steps += [action(24, "ai-test-state")]
        report = run("model_emoji_" + str(scale), steps, scale=scale, frames=30)
        selected, changed = states(report)
        assert selected["modelMenuOpen"] and changed["modelMenuOpen"]
        assert selected["model"] == changed["model"] == "gpt-6.1-terra"
        assert selected["effort"] == "low" and changed["effort"] == "high"
        glyphs = selected["fontGlyphs"]
        assert [glyph["codepoint"] for glyph in glyphs] == list(map(ord, probe)), glyphs
        assert all(glyph["present"] and glyph["visible"] for glyph in glyphs), glyphs
        assert glyphs[0]["colored"] and not any(glyph["colored"] for glyph in glyphs[1:]), glyphs
        assert all("ai-model-option:" + model["id"] in report["controls"] for model in models)
        check_color("model_emoji_" + str(scale), report)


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


def draft_and_execute_checks(run):
    seed = [action(2, "ai-config", permission=2),
            action(4, "ai-prompt", text="正在执行的第一轮"), action(6, "ai-test-begin")]
    prepared = run("busy_composer_keeps_next_draft", seed + hover_click(10, "ai-input") + [
        action(13, "text", value="下一轮：把标题改成背包"), action(16, "ai-test-state")])
    assert prepared["ai"]["busy"]
    draft(prepared, "下一轮：把标题改成背包")
    assert [item["text"] for item in messages(prepared) if item["role"] == "你"] == ["正在执行的第一轮"]

    for allow in (False, True):
        approval = run("approve_edit_" + str(allow), [action(2, "ai-config", permission=1),
            action(4, "ai-test-begin"), edit(7, "Approved change"), action(10, "ai-test-state"),
            action(13, "ai-approve", allow=allow), action(16, "ai-test-state")])
        assert not states(approval)[0]["dirty"]
        assert approval["dirty"] == allow
        assert approval["document"][2]["_string"] == ("Approved change" if allow else "Original")


def asynchronous_failure_checks(run):
    submitted = "检查连接失败后是否保留这次需求"
    seed = [action(2, "ai-config", permission=2),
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
        assert "ai-mode" not in report["controls"]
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
        for name in ("ai-input", "ai-send", "ai-model", "ai-composer"):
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
        for name in ("ai-input", "ai-send", "ai-model", "ai-plus", "ai-slash", "ai-composer"):
            rect = sized["controls"][name]
            assert panel_rect[0] <= rect[0] < rect[2] <= panel_rect[2] + 1, (width, name, rect)
            assert panel_rect[1] <= rect[1] < rect[3] <= panel_rect[3] + 1, (width, name, rect)


def history_question_checks(run):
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

    question = run("question_answer_real_composer", [action(2, "ai-config"),
        action(4, "ai-test-begin"), call(7, "ask_user", question="标题要使用什么文字？", options=["背包", "仓库"]),
        action(10, "ai-test-state")] + hover_click(13, "ai-answer:answer") + [
        action(16, "text", value="使用背包" )] + hover_click(20, "ai-answer-submit") + [action(24, "ai-test-state")])
    assert states(question)[0]["ai"]["question"]
    assert not states(question)[-1]["ai"]["question"]
    assert any(message["role"] == "你" and message["text"] == "使用背包" for message in messages(question))
    assert not question["dirty"]


def pending_interaction_scroll_checks(run):
    history = "\n".join(f"历史消息第 {index} 行" for index in range(100))

    question = run("question_reveals_bottom_after_manual_scroll", [
        action(2, "ai-config"), action(4, "ai-test-begin"),
        action(6, "ai-test-text", text=history), action(8, "ai-test-state"),
    ] + wheel(11, "ai-history", 100) + [
        call(15, "ask_user", question="请选择标题文字", options=["背包", "仓库"]),
        action(19, "ai-test-state"),
    ] + wheel(23, "ai-history", 2) + [action(27, "ai-test-state")], frames=31)
    question_states = states(question)
    revealed = question_states[1]
    assert revealed["ai"]["question"]
    assert revealed["aiHistoryScrollMaxY"] > 0
    assert revealed["aiHistoryScrollY"] >= revealed["aiHistoryScrollMaxY"] - 2
    assert question["controls"]["ai-answer-submit"]
    assert question_states[-1]["aiHistoryScrollY"] < question_states[-1]["aiHistoryScrollMaxY"] - 2

    approval = run("approval_reveals_bottom_after_manual_scroll", [
        action(2, "ai-config", permission=1), action(4, "ai-test-begin"),
        action(6, "ai-test-text", text=history), action(8, "ai-test-state"),
    ] + wheel(11, "ai-history", 100) + [
        edit(15, "滚到底部后确认"), action(19, "ai-test-state")])
    approval_state = states(approval)[1]
    assert approval_state["ai"]["approval"]
    assert approval_state["aiHistoryScrollMaxY"] > 0
    assert approval_state["aiHistoryScrollY"] >= approval_state["aiHistoryScrollMaxY"] - 2
    assert approval["controls"]["ai-approve"]


def skill_checks(run):
    entries = [{"id": "/title", "name": "title", "description": "标题调整", "trigger": "/"}]
    r = run("native_completion_selection", [action(2,"ai-config",completions=entries),
        action(4,"ai-prompt",text="/ti")] + hover_click(6,"ai-input") +
        tabs.key(10,"end") + tabs.key(14,"enter") + [action(18,"ai-test-state")])
    latest=states(r)[-1]
    assert not latest["ai"]["busy"], latest
    assert any(text == "/title " for text in latest["ai"]["drafts"].values()), latest
    r=run("native_completion_tab",[action(2,"ai-config",completions=entries),action(4,"ai-prompt",text="/ti")]+hover_click(6,"ai-input")+tabs.key(10,"end")+tabs.key(14,"tab")+[action(18,"ai-test-state")])
    assert "/title " in states(r)[-1]["ai"]["drafts"].values()
    r=run("native_completion_escape",[action(2,"ai-config",completions=entries),action(4,"ai-prompt",text="/ti")]+hover_click(6,"ai-input")+tabs.key(10,"end")+tabs.key(14,"escape")+[action(18,"ai-test-state")])
    assert not states(r)[-1]["completionOpen"] and "/ti" in states(r)[-1]["ai"]["drafts"].values()
    dollar=[{"id":"native-a","name":"title","description":"原生技能","trigger":"$","path":"C:/skills/a/SKILL.md"}]
    r=run("native_completion_mouse",[action(2,"ai-config",provider=1,completions=dollar),action(4,"ai-prompt",text="$ti")]+hover_click(6,"ai-input")+tabs.key(10,"end")+hover_click(14,"ai-completion:native-a")+[action(18,"ai-test-state")])
    assert "$title " in states(r)[-1]["ai"]["drafts"].values()
    assert not states(r)[-1]["ai"]["busy"]


def composer_command_checks(run):
    config = [action(2, "ai-config", completions=[
        {"id": "test-command", "name": "zztest", "description": "测试命令", "trigger": "/"}])]
    for index, (original, expected) in enumerate((
            ("", "/"), ("中文草稿\n第二行", "/ 中文草稿\n第二行"),
            (" \n\t", "/  \n\t"), ("/plan 草稿", "/plan 草稿"),
            (" \n/zztest 草稿", " \n/zztest 草稿"))):
        steps = config + [action(4, "ai-prompt", text=original)]
        steps += hover_click(7, "ai-slash") + [action(11, "ai-test-state")]
        steps += hover_click(14, "ai-slash") + [action(18, "ai-test-state")]
        steps += tabs.key(21, "escape") + [action(25, "ai-test-state")]
        steps += hover_click(28, "ai-slash") + [action(32, "ai-test-state")]
        result = run("composer_command_draft_" + str(index), steps, frames=36)
        first, repeated, closed, reopened = states(result)
        assert all(state["draft"] == expected and not state["ai"]["busy"] for state in states(result))
        assert first["completionOpen"] and repeated["completionOpen"] and reopened["completionOpen"]
        assert not closed["completionOpen"] and not messages(result)
        assert any(item["id"] == "test-command" for item in reopened["completionItems"])

    # Typing immediately after clicking proves focus/caret placement; choose the
    # filtered command through each existing selection path without submitting.
    for method in ("enter", "tab", "mouse"):
        steps = config + [action(4, "ai-prompt", text="中文\n草稿")]
        steps += hover_click(7, "ai-slash") + [action(11, "text", value="zz")]
        steps += [action(15, "ai-test-state")]
        steps += hover_click(18, "ai-completion:test-command") if method == "mouse" else tabs.key(18, method)
        steps += [action(23, "ai-test-state")]
        result = run("composer_command_select_" + method, steps, frames=27)
        filtered, selected = states(result)
        assert filtered["draft"] == "/zz 中文\n草稿" and len(filtered["completionItems"]) == 1
        assert selected["draft"] == "/zztest  中文\n草稿" and not selected["ai"]["busy"]
        assert not messages(result)

    for scale in (1, 1.5, 2):
        for width in (200, 560):
            steps = config + [action(3, "list-panel", width=width * scale)]
            steps += hover_click(7, "ai-slash")
            if width == 200:
                # The list panel normally clamps to a width that fits one row.
                # Shrink the viewport with the popup open to exercise wrapping
                # and live popup alignment under constrained workspace widths.
                steps += [action(11, "viewport-size", width=int(700 * scale), height=int(640 * scale))]
            steps += [action(16, "ai-test-state")]
            result = run(f"composer_command_width_{width}_{scale}", steps, scale=scale, frames=22)
            controls = result["controls"]
            composer, popup = controls["ai-composer"], controls["ai-completions"]
            assert abs(composer[0] - popup[0]) <= 1 and abs(composer[2] - popup[2]) <= 1, (composer, popup)
            plus, slash = controls["ai-plus"], controls["ai-slash"]
            assert plus[1] == slash[1] and plus[2] < slash[0]
            assert abs((plus[2] - plus[0]) - (slash[2] - slash[0])) <= 1
            for name in ("ai-plus", "ai-slash", "ai-model", "ai-context-usage", "ai-send"):
                rect = controls[name]
                assert composer[0] <= rect[0] < rect[2] <= composer[2] + 1, (name, rect, composer)
                assert composer[1] <= rect[1] < rect[3] <= composer[3] + 1, (name, rect, composer)
            if width == 200:
                assert controls["ai-model"][1] > slash[1]
            else:
                assert controls["ai-model"][1] == slash[1]

    run("composer_attachment_tooltip", config + [action(7, "hover", target="ai-plus")], frames=24)


def command_draft_navigation_checks(run):
    original = "已有中文需求\n第二行继续保留"
    config = [action(2, "ai-config")]
    steps = config + [action(4, "ai-prompt", text=original)]
    steps += hover_click(7, "ai-slash") + hover_click(12, "ai-completion:local:plan")
    steps += [action(17, "ai-test-state")]
    steps += hover_click(20, "ai-slash") + hover_click(25, "ai-completion:local:execute")
    steps += [action(30, "ai-test-state")]
    result = run("command_mouse_modes_keep_draft", steps, frames=34)
    planned, executed = states(result)
    assert planned["mode"] == "plan" and executed["mode"] == "execute"
    assert planned["draft"] == executed["draft"] == original
    assert not result["ai"]["busy"] and not any(m["role"] == "你" for m in messages(result))

    for command in ("plan", "execute"):
        single_line = "保留原本的中文说明"
        steps = config + [action(4, "ai-prompt", text=single_line)] + hover_click(7, "ai-input")
        steps += tabs.key(11, "home") + [action(14, "text", value="/")]
        steps += hover_click(19, "ai-completion:local:" + command) + [action(24, "ai-test-state")]
        result = run("command_typed_slash_preserves_" + command, steps, frames=28)
        selected = states(result)[0]
        assert selected["mode"] == command and selected["draft"] == single_line, selected["draft"]
        assert not result["ai"]["busy"] and not any(m["role"] == "你" for m in messages(result))

    steps = config + [action(4, "ai-prompt", text=original)] + hover_click(7, "ai-slash")
    steps += tabs.key(12, "down") + [action(16, "ai-test-state")]
    steps += tabs.key(19, "up") + [action(23, "ai-test-state")]
    steps += tabs.key(26, "enter") + [action(30, "ai-test-state")]
    steps += hover_click(33, "ai-slash") + tabs.key(38, "down") + tabs.key(42, "enter")
    steps += [action(46, "ai-test-state")]
    result = run("command_arrows_keep_multiline_caret", steps, frames=50)
    down, up, selected, executed = states(result)
    assert down["completionOpen"] and down["completionIndex"] == 1
    assert up["completionOpen"] and up["completionIndex"] == 0
    assert down["draft"] == up["draft"] == "/ " + original
    assert selected["mode"] == "plan" and selected["draft"] == original
    assert executed["mode"] == "execute" and executed["draft"] == original
    assert not result["ai"]["busy"] and not any(m["role"] == "你" for m in messages(result))

    entries = [{"id": f"command-{i}", "name": f"cmd{i:02}", "trigger": "/"} for i in range(40)]
    steps = [action(2, "ai-config", completions=entries), action(4, "ai-prompt", text="/ " + original)]
    steps += hover_click(7, "ai-slash") + tabs.key(12, "up") + [action(16, "ai-test-state")]
    steps += tabs.key(19, "down") + [action(23, "ai-test-state")]
    steps += [action(26, "key", key="down", down=True), action(55, "key", key="down", down=False),
              action(59, "ai-test-state")]
    steps += tabs.key(62, "escape") + [action(66, "ai-test-state")]
    result = run("command_arrows_wrap_repeat_and_escape", steps, frames=70)
    last, first, repeated, closed = states(result)
    assert last["completionIndex"] == 43 and last["completionScrollY"] > 0
    assert first["completionIndex"] == 0 and first["completionScrollY"] < 2
    assert repeated["completionOpen"] and repeated["completionIndex"] > 1
    assert not closed["completionOpen"]
    assert all(state["draft"] == "/ " + original for state in states(result))


def command_caret_checks(run, lifecycle=False):
    original, marker = "甲乙\n丙丁戊", "【续】"
    entries = [
        {"id": "caret-command", "name": "zztest", "trigger": "/"},
        {"id": "caret-skill", "name": "xxskill", "trigger": "$", "kind": "skill", "path": "C:/test/SKILL.md"}]

    def position(frame, offset):
        steps = [action(frame, "key", key="ctrl", down=True)] + tabs.key(frame + 1, "home")
        steps += [action(frame + 3, "key", key="ctrl", down=False)]
        frame += 5
        for _ in range(offset):
            steps += tabs.key(frame, "right")
            frame += 3
        return steps, frame + 2

    def seed(offset, selected=0, text=original):
        steps = [action(2, "ai-config", completions=entries), action(4, "ai-prompt", text=text)]
        steps += hover_click(7, "ai-input")
        moves, frame = position(11, offset)
        steps += moves
        if selected:
            steps += [action(frame, "key", key="shift", down=True)]
            for _ in range(selected):
                frame += 3
                steps += tabs.key(frame, "right")
            frame += 3
            steps += [action(frame, "key", key="shift", down=False)]
            frame += 3
        return steps, frame

    def choose(steps, frame, command, method="mouse", repeat=False):
        steps += hover_click(frame, "ai-slash")
        query, target, prefix = {
            "plan": ("pl", "local:plan", ""), "execute": ("ex", "local:execute", ""),
            "native": ("zz", "caret-command", "/zztest  "),
            "skill": ("xx", "caret-skill", "/skill:xxskill  "),
            "model": ("mo", "local:model", ""), "new": ("ne", "local:new", "")}[command]
        steps += [action(frame + 4, "text", value=query)]
        frame += 8
        if repeat:
            steps += hover_click(frame, "ai-slash")
            frame += 5
        steps += hover_click(frame, "ai-completion:" + target) if method == "mouse" else tabs.key(frame, method)
        return frame + 5, prefix

    def verify(name, steps, frame, expected):
        steps += [action(frame, "text", value=marker), action(frame + 4, "ai-test-state")]
        result = run(name, steps, frames=frame + 8)
        assert states(result)[-1]["draft"] == expected, states(result)[-1]["draft"]
        assert not result["ai"]["busy"] and not any(m["role"] == "你" for m in messages(result))
        return result

    if not lifecycle:
        cases = (("plan", "mouse", 0), ("plan", "enter", 4), ("execute", "enter", len(original)),
                 ("native", "mouse", 4), ("native", "tab", 0), ("native", "enter", len(original)),
                 ("skill", "tab", 4), ("skill", "mouse", len(original)), ("skill", "enter", 0))
        for command, method, offset in cases:
            steps, frame = seed(offset)
            frame, prefix = choose(steps, frame, command, method, repeat=command == "native" and method == "mouse")
            verify(f"caret_restore_{command}_{method}_{offset}", steps, frame,
                   prefix + original[:offset] + marker + original[offset:])

        for command, method in (("plan", "mouse"), ("native", "tab"), ("skill", "enter")):
            steps, frame = seed(1, selected=3)
            frame, prefix = choose(steps, frame, command, method)
            verify(f"caret_selection_{command}", steps, frame, prefix + original[:1] + marker + original[4:])
        return

    for close in ("confirm", "escape"):
        steps, frame = seed(4)
        frame, _ = choose(steps, frame, "model")
        frame += 3  # The local command opens its popup after input focus returns.
        steps += hover_click(frame, "ai-model-confirm") if close == "confirm" else tabs.key(frame, "escape")
        verify("caret_model_" + close, steps, frame + 5, original[:4] + marker + original[4:])

    steps, frame = seed(len(original))
    frame, _ = choose(steps, frame, "new")
    verify("caret_new_chat_isolated", steps, frame + 3, marker)

    # Cancellation, body navigation and an external draft replacement must drop
    # the saved end-of-body caret. A later typed completion uses its normal end.
    for cancel in ("escape", "outside", "body", "replace"):
        steps, frame = seed(len(original))
        steps += hover_click(frame, "ai-slash")
        frame += 5
        if cancel == "escape":
            steps += tabs.key(frame, "escape")
            frame += 4
        elif cancel == "outside":
            steps += hover_click(frame, "ai-history") + [action(frame + 4, "ai-test-state")]
            steps += hover_click(frame + 7, "ai-input")
            frame += 11
        elif cancel == "body":
            steps += [action(frame, "key", key="ctrl", down=True)] + tabs.key(frame + 1, "end")
            steps += [action(frame + 3, "key", key="ctrl", down=False)]
            frame += 6
        else:
            steps += [action(frame, "ai-prompt", text="/ " + original)]
            frame += 4
        moves, frame = position(frame, 1)
        steps += moves + [action(frame, "text", value="zz")]
        steps += tabs.key(frame + 4, "tab")
        result = verify("caret_invalidated_" + cancel, steps, frame + 8, "/zztest " + marker + " " + original)
        if cancel == "outside":
            assert not states(result)[0]["completionOpen"]

    # Reusing an existing command maps an original caret inside that token to
    # the replacement's end instead of leaving it inside a UTF-8 character.
    steps, frame = seed(3, text="/zztest " + original)
    steps += hover_click(frame, "ai-slash") + hover_click(frame + 5, "ai-completion:caret-command")
    verify("caret_inside_replaced_command", steps, frame + 10, "/zztest " + marker + " " + original)


def command_caret_lifecycle_checks(run):
    command_caret_checks(run, lifecycle=True)


def command_caret_session_checks(run):
    original = "原对话正文"
    config = [action(2, "ai-config", completions=[{"id": "caret-command", "name": "zztest", "trigger": "/"}]),
              action(4, "ai-prompt", text=original), action(6, "ai-test-state")]
    probe = run("caret_session_probe", config, frames=10)
    old_key = states(probe)[0]["currentConversation"]
    steps = config + hover_click(9, "ai-slash") + [action(14, "ai-new-chat"),
        action(17, "ai-prompt", text="独立草稿"), action(21, "text", value="续"), action(25, "ai-test-state"),
        action(29, "ai-select-chat", key=old_key)] + hover_click(33, "ai-input")
    steps += [action(37, "key", key="ctrl", down=True)] + tabs.key(38, "home")
    steps += [action(40, "key", key="ctrl", down=False)] + tabs.key(43, "right")
    steps += [action(47, "text", value="zz")] + tabs.key(51, "tab")
    steps += [action(55, "text", value="续"), action(59, "ai-test-state")]
    result = run("caret_session_switch_invalidates", steps, frames=63)
    before, other, returned = states(result)
    assert other["draft"] == "独立草稿续" and other["currentConversation"] != before["currentConversation"]
    assert returned["draft"] == "/zztest 续 " + original, returned["draft"]
    assert not result["ai"]["busy"]


def slash_checks(run):
    entries = [{"id": f"command-{i}", "name": f"cmd{i:02}", "description": "native command", "trigger": "/"} for i in range(20)]
    entries += [{"id": f"skill-{i}", "name": f"skill{i:02}", "description": "needle 中文技能",
                 "trigger": "$", "kind": "skill", "path": f"C:/skills/{i}/SKILL.md"} for i in range(60)]
    seed = [action(2,"ai-config",provider=1,completions=entries),action(4,"ai-prompt",text="/")]
    opened = seed + hover_click(6,"ai-input") + tabs.key(10,"end")
    steps = opened + [action(13,"ai-test-state")] + wheel(16,"ai-completions",-60)
    steps += [action(21,"ai-test-state"),action(25,"ai-test-state")]
    steps += hover_click(28,"ai-input") + tabs.key(31,"end") + [action(34,"text",value="needle"),action(40,"ai-test-state")]
    result=run("slash_scroll_then_filter",steps,frames=44)
    initial,scrolled,held,filtered=states(result)
    items=initial["completionItems"]
    assert all(item["local"] for item in items[:4]) and all(item["skill"] for item in items[24:])
    assert scrolled["completionScrollY"]>100 and abs(scrolled["completionScrollY"]-held["completionScrollY"])<2
    assert filtered["completionIndex"]==0 and filtered["completionScrollY"]<2, filtered
    assert len(filtered["completionItems"])==60 and all(item["skill"] for item in filtered["completionItems"])
    steps += tabs.key(46,"ctrl+a") + [action(49,"text",value="/skill:skill59"),action(55,"ai-test-state")]
    steps += tabs.key(58,"ctrl+a") + [action(61,"text",value="/no-match-at-all"),action(67,"ai-test-state")]
    steps += tabs.key(70,"ctrl+a") + [action(73,"text",value="/"),action(79,"ai-test-state")]
    result=run("slash_filter_single_empty_reset",steps,frames=83)
    one,empty,reset=states(result)[-3:]
    assert [item["id"] for item in one["completionItems"]]==["skill-59"] and one["completionScrollY"]<2
    assert empty["completionItems"]==[] and reset["completionScrollY"]<2 and len(reset["completionItems"])==84
    navigation=opened
    for frame in range(14,51,3): navigation+=tabs.key(frame,"down")
    navigation += [action(56,"ai-test-state"),action(59,"ai-config",completions=entries[20:]),action(64,"ai-test-state")]
    navigation += tabs.key(67,"escape")+[action(71,"ai-test-state"),action(74,"text",value="s"),action(80,"ai-test-state")]
    result=run("slash_keyboard_refresh_reopen",navigation,frames=84)
    down,refreshed,closed,reopened=states(result)
    assert down["completionIndex"]>6 and down["completionScrollY"]>0
    assert refreshed["completionIndex"]==0 and refreshed["completionScrollY"]<2
    assert not closed["completionOpen"] and reopened["completionOpen"] and reopened["completionScrollY"]<2
    result=run("slash_skill_reference",[action(2,"ai-config",provider=1,completions=entries),action(4,"ai-prompt",text="/skill:skill59")]+
        hover_click(6,"ai-input")+tabs.key(10,"end")+tabs.key(14,"enter")+[action(19,"ai-test-state"),
        action(22,"text",value="inspect"),action(26,"ai-test-begin"),action(30,"ai-test-state"),action(34,"ai-test-end")],frames=38)
    selected,sent=states(result)
    assert selected["draft"]=="/skill:skill59 " and sent["ai"]["sentPrompt"].startswith("$skill59 inspect")
    result=run("slash_plan_failure_draft",[action(2,"ai-config",exe=str(OUT/"missing.exe")),action(4,"ai-prompt",text="/plan preserve this"),
        action(6,"ai-start"),action(12,"ai-test-state")],frames=16)
    assert states(result)[0]["mode"]=="plan" and states(result)[0]["draft"]=="preserve this"
    for provider in range(3):
        setup=[action(2,"ai-config",provider=provider,completions=entries),action(4,"ai-prompt",text="/pl")]
        steps=setup+hover_click(6,"ai-input")+tabs.key(10,"end")+tabs.key(14,"enter")+[action(19,"ai-test-state")]
        steps += [action(22,"ai-prompt",text="/execute")]+hover_click(24,"ai-input")+tabs.key(28,"end")+tabs.key(32,"tab")+[action(37,"ai-test-state")]
        steps += [action(40,"ai-start"),action(44,"ai-test-state"),action(47,"ai-prompt",text="/model"),action(50,"ai-start"),action(55,"ai-test-state")]
        result=run(f"slash_local_commands_{provider}",steps,frames=59)
        plan,tabbed,execute,model=states(result)
        assert plan["mode"]==tabbed["mode"]=="plan" and not plan["ai"]["busy"]
        assert tabbed["draft"]=="/execute " and execute["mode"]=="execute"
        assert model["modelMenuOpen"] and not model["ai"]["busy"]
    result=run("slash_plan_turn_guard",[
        action(2,"ai-config"),action(4,"ai-prompt",text="/plan inspect"),action(6,"ai-test-begin"),action(10,"ai-test-state"),
        edit(13,"must not change"),action(17,"ai-prompt",text="/execute"),action(20,"ai-start"),action(24,"ai-test-state"),edit(27,"still forbidden"),
        action(30,"ai-test-end"),action(33,"ai-prompt",text="execute next"),action(36,"ai-test-begin"),action(40,"ai-test-state"),edit(43,"allowed"),action(47,"ai-test-end")],frames=51)
    before,switched,next_turn=states(result)
    assert before["mode"]=="plan" and before["ai"]["activePermission"]==0
    assert switched["mode"]=="execute" and switched["ai"]["activePermission"]==0
    assert next_turn["ai"]["activePermission"]==2
    replies=panel.responses(result)
    assert not replies[0]["ok"] and not replies[1]["ok"] and replies[2]["ok"], replies
    result=run("slash_new_conversation_mode",[action(2,"ai-config"),action(4,"ai-prompt",text="/plan"),action(6,"ai-start"),
        action(10,"ai-test-state"),action(13,"ai-prompt",text="/new"),action(15,"ai-start"),action(19,"ai-test-state")],frames=23)
    old,new=states(result)
    assert old["currentConversation"]!=new["currentConversation"] and old["mode"]=="plan" and new["mode"]=="execute"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--case", default="")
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

    for check in (keyboard_checks, model_menu_checks, model_emoji_checks, copy_checks, draft_and_execute_checks,
                  asynchronous_failure_checks, layout_checks, history_question_checks,
                  pending_interaction_scroll_checks, skill_checks, composer_command_checks, command_draft_navigation_checks,
                  command_caret_checks, command_caret_lifecycle_checks, command_caret_session_checks, slash_checks):
        if not args.case or args.case in check.__name__: check(run)
    print("All AI conversation experience checks passed.", flush=True)


if __name__ == "__main__":
    main()
