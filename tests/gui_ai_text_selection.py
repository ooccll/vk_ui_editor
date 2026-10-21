"""Cross-message text selection through actual ImGui mouse/keyboard events."""
import argparse
import json
import os
from pathlib import Path
from PIL import Image

import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_text_selection"
action = panel.action


def seed_messages(items):
    return [action(2, "ai-config")] + [
        action(4, "ai-test-text", role=role, text=text) for role, text in items]


def drag(frame, first, last, reverse=False):
    start, end = (last, first) if reverse else (first, last)
    x1, x2 = (.999, 0) if reverse else (0, .999)
    y1, y2 = (.99, .01) if reverse else (.01, .99)
    return [action(frame - 1, "hover", target=start, x=x1, y=y1),
            action(frame, "click", target=start, x=x1, y=y1),
            action(frame + 2, "hover", target=end, x=x2, y=y2),
            action(frame + 4, "release", target=end, x=x2, y=y2)]


def key_with(frame, key, modifier):
    return [action(frame - 1, "key", key=modifier, down=True)] + tabs.key(frame, key) + [
        action(frame + 2, "key", key=modifier, down=False)]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")
    panel.PREFABS = OUT / "中文工程/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    tabs.OUT = OUT
    tabs.reset_files = panel.reset_files

    def run(name, actions, **kwargs):
        try:
            result = tabs.run(args.exe, name, actions, root=panel.PREFABS, source=panel.WORKING,
                              frames=kwargs.pop("frames", 48), **kwargs)
        except AssertionError:
            report = OUT / (name + ".json")
            if report.exists():
                errors = [e["error"] for e in json.loads(report.read_text(encoding="utf-8"))["events"] if e["error"]]
                if errors:
                    raise AssertionError((name, errors)) from None
            raise
        assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture(), name
        return result

    logs = ["读取节点树：完成", "读取关闭按钮：完成", "调整位置：完成"]
    seed = seed_messages([("操作", line) for line in logs])
    for reverse in (False, True):
        report = run("three_logs_" + str(reverse), seed + drag(10, "ai-message:1", "ai-message:3", reverse) + tabs.key(18, "ctrl+c"))
        assert report["clipboard"] == "\n".join(logs), repr(report["clipboard"])

    mixed = [("你", "请调整关闭按钮"), ("AI", "先检查当前界面。"), ("操作", logs[0]),
             ("操作", logs[1]), ("完成", "位置修改完成。")]
    expected = "请调整关闭按钮\n\n先检查当前界面。\n\n" + "\n".join(logs[:2]) + "\n\n完成\n位置修改完成。"
    mixed_seed = seed_messages(mixed)
    for scale in (1, 1.5, 2):
        report = run("mixed_roles_scale_" + str(scale), mixed_seed +
                     drag(10, "ai-message:1", "ai-message:5") + tabs.key(18, "ctrl+c"), scale=scale)
        assert report["clipboard"] == expected, repr(report["clipboard"])

    text = "甲乙丙丁戊己庚辛壬癸" * 6 + "\n\n  第二段保留缩进与原始换行。\n"
    for width in (240, 560):
        report = run("wrapped_width_" + str(width), seed_messages([("AI", text), ("操作", logs[0])]) +
                     [action(6, "list-panel", width=width)] + drag(10, "ai-message:1", "ai-message:2") + tabs.key(18, "ctrl+c"))
        assert report["clipboard"] == text + "\n\n" + logs[0], repr(report["clipboard"])

    partial_seed = seed_messages([("AI", "甲乙丙丁戊己庚辛壬癸")])
    probe = run("partial_geometry", partial_seed)
    rect = probe["controls"]["ai-message:1"]
    # Measure the rendered ten-character sample, rather than assuming font ascent equals glyph width.
    bitmap = Image.open(OUT / "partial_geometry.png").convert("L")
    ink = bitmap.crop(tuple(int(v) for v in rect)).point(lambda value: 255 if value > 160 else 0).getbbox()
    assert ink
    glyph = (ink[2] - ink[0]) / 10
    y = (rect[1] + rect[3]) / 2
    selected = run("partial_utf8_mouse", partial_seed + [
        action(9, "pointer", x=rect[0] + 2 + glyph * 2, y=y),
        action(10, "pointer", x=rect[0] + 2 + glyph * 2, y=y, down=True),
        action(12, "pointer", x=rect[0] + 2 + glyph * 5, y=y),
        action(14, "pointer", x=rect[0] + 2 + glyph * 5, y=y, down=False)] + tabs.key(18, "ctrl+c"))
    assert selected["clipboard"] == "丙丁戊", repr(selected["clipboard"])

    keyboard = run("shift_keyboard_utf8", partial_seed + hover_click(9, "ai-message:1", x=0) +
                   tabs.key(13, "home") + [action(16, "key", key="shift", down=True)] +
                   tabs.key(18, "right") + tabs.key(21, "right") + [action(24, "key", key="shift", down=False)] + tabs.key(27, "ctrl+c"))
    assert keyboard["clipboard"] == "甲乙", repr(keyboard["clipboard"])
    all_text = run("ctrl_a_whole_history", mixed_seed + hover_click(10, "ai-message:3") +
                   tabs.key(15, "ctrl+a") + tabs.key(19, "ctrl+c"))
    assert all_text["clipboard"] == expected, repr(all_text["clipboard"])

    word_seed = seed_messages([("AI", "hello world")])
    word = run("double_click_word", word_seed + hover_click(9, "ai-message:1", x=.02) +
               hover_click(14, "ai-message:1", x=.02) + tabs.key(21, "ctrl+c"))
    assert word["clipboard"] == "hello", repr(word["clipboard"])

    menu = run("selection_context_menu", seed + drag(10, "ai-message:1", "ai-message:3") +
               hover_click(19, "ai-message:2", button=1) + hover_click(25, "ai-copy-selection"))
    assert menu["clipboard"] == "\n".join(logs), repr(menu["clipboard"])

    original, delta = "原来的中文回答\n第二行", "\n新到达的流式内容"
    stream_seed = seed_messages([("AI", original)]) + drag(10, "ai-message:1", "ai-message:1") + [
        action(17, "ai-test-text", text=delta, delta=True)]
    frozen = run("streaming_selection_freezes", stream_seed + tabs.key(21, "ctrl+c"))
    assert frozen["clipboard"] == original, repr(frozen["clipboard"])
    refreshed = run("streaming_blur_refreshes", stream_seed + hover_click(21, "ai-input") +
                    hover_click(27, "ai-message:1") + tabs.key(31, "ctrl+a") + tabs.key(35, "ctrl+c"))
    assert refreshed["clipboard"] == original + delta, repr(refreshed["clipboard"])

    input_focus = run("composer_owns_copy_after_history", seed + drag(10, "ai-message:1", "ai-message:3") +
                      hover_click(19, "ai-input") + [action(22, "text", value="输入框草稿")] +
                      tabs.key(26, "ctrl+a") + tabs.key(30, "ctrl+c"))
    assert input_focus["clipboard"] == "输入框草稿", repr(input_focus["clipboard"])
    switched = run("new_conversation_has_independent_selection", seed + drag(10, "ai-message:1", "ai-message:3") + [
        action(18, "ai-new-chat"), action(21, "ai-test-text", text="第二段对话")] +
        hover_click(25, "ai-message:1") + tabs.key(29, "ctrl+a") + tabs.key(33, "ctrl+c"))
    assert switched["clipboard"] == "第二段对话", repr(switched["clipboard"])

    long_logs = [f"第 {i:02d} 条操作记录：完成" for i in range(40)]
    long_seed = seed_messages([("操作", line) for line in long_logs]) + hover_click(8, "ai-message:40") + key_with(12, "home", "ctrl")
    top = run("long_history_top", long_seed)
    history = top["controls"]["ai-history"]
    x, bottom = history[0] + 12, history[3] - 1
    auto = run("drag_edge_auto_scroll", long_seed + [
        action(22, "click", target="ai-message:1", x=0, y=.1),
        action(24, "pointer", x=x, y=bottom + 45),
        action(80, "pointer", x=x, y=bottom + 45, down=False)] + tabs.key(85, "ctrl+c"), frames=94)
    assert auto["clipboard"].startswith(long_logs[0] + "\n"), repr(auto["clipboard"])
    assert auto["clipboard"].count("操作记录") >= 8, repr(auto["clipboard"])
    print("All cross-message AI text selection checks passed.", flush=True)


if __name__ == "__main__":
    main()
