"""AI composer input history through real ImGui keyboard events and isolated state.

Turns use the existing simulated CLI; submissions, draft recovery, preferences
and widget callbacks follow production paths. No model account is required.
"""
import argparse
import json
import os
from pathlib import Path

from PIL import Image
import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_input_history"
action = panel.action


def states(report):
    return [event for event in report["events"] if event["op"] == "ai-test-state"]


def observed(report):
    return [event["draft"] for event in states(report)]


def history(report):
    return report["ai"]["inputHistory"]


def submit(frame, text, complete=True):
    steps = [action(frame, "ai-prompt", text=text), action(frame + 1, "ai-test-begin")]
    if complete:
        steps += [action(frame + 3, "ai-test-complete")]
    return steps


def press(frame, key):
    return tabs.key(frame, key) + [action(frame + 2, "ai-test-state")]


def modified(frame, key, modifier):
    return [action(frame - 1, "key", key=modifier, down=True)] + tabs.key(frame, key) + [
        action(frame + 2, "key", key=modifier, down=False), action(frame + 3, "ai-test-state")]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--only", help="Run case names containing this text")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")
    panel.OUT = tabs.OUT = OUT
    panel.PREFABS = OUT / "中文历史工程/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    tabs.reset_files = panel.reset_files
    count = 0

    def run(name, steps, check, required=False, **kwargs):
        nonlocal count
        if args.only and args.only not in name and not required:
            return None
        try:
            report = tabs.run(args.exe, name, steps, frames=kwargs.pop("frames", 64),
                              root=panel.PREFABS, source=panel.WORKING, **kwargs)
        except AssertionError:
            path = OUT / (name + ".json")
            if path.exists():
                errors = [event["error"] for event in json.loads(path.read_text(encoding="utf-8"))["events"]
                          if event["error"]]
                if errors:
                    raise AssertionError((name, errors)) from None
            raise
        assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture(), name
        check(report)
        count += 1
        return report

    def expect_drafts(*expected):
        def check(report):
            assert observed(report) == list(expected), observed(report)
        return check

    config = [action(2, "ai-config")]
    old = "第一条：调整标题"
    recent = "  第二条中文\n第二行保留缩进与换行\n"
    seed = config + submit(4, old) + submit(10, recent)
    focused = seed + hover_click(16, "ai-input")

    run("empty_history", config + hover_click(6, "ai-input") + press(10, "up") + press(15, "down"),
        expect_drafts("", ""))
    for scale in (1, 1.5, 2):
        run("navigation_boundaries_" + str(scale), focused + press(20, "down") + press(25, "up") +
            press(30, "up") + press(35, "up") + press(40, "down") + press(45, "down") + press(50, "down"),
            expect_drafts("", recent, old, old, recent, "", ""), scale=scale)

    run("nonempty_draft_protected", focused + [action(20, "text", value="自己写的\n新草稿")] +
        press(25, "up") + press(30, "down"), expect_drafts("自己写的\n新草稿", "自己写的\n新草稿"))
    run("whitespace_is_not_empty", seed + [action(16, "ai-prompt", text=" \n\t")] +
        hover_click(20, "ai-input") + press(25, "up"), expect_drafts(" \n\t"))
    run("edit_exits_browsing", focused + press(20, "up") + [action(25, "text", value="补充")] +
        press(30, "up") + press(35, "down"), expect_drafts(recent, recent + "补充", recent + "补充"))
    run("clear_restarts_at_latest", focused + press(20, "up") + press(25, "up") +
        tabs.key(30, "ctrl+a") + tabs.key(34, "backspace") + press(38, "up"),
        expect_drafts(recent, old, recent))
    # Navigation places the caret after the complete UTF-8/multiline recall.
    run("caret_at_end_after_recall", focused + press(20, "up") + press(25, "up") +
        [action(30, "text", value="末尾"), action(33, "ai-test-state")], expect_drafts(recent, old, old + "末尾"))

    long_text = "长中文历史，需要动态扩容。" * 500 + "\n末行"
    run("long_recall_resizes_buffer", config + submit(4, long_text) + [action(10, "ai-new-chat")] +
        hover_click(14, "ai-input") + press(20, "up"), expect_drafts(long_text))
    for modifier in ("shift", "ctrl", "alt", "super"):
        run("modifier_" + modifier, focused + modified(20, "up", modifier) + press(27, "up") +
            modified(32, "down", modifier) + press(39, "up"), expect_drafts("", recent, recent, old))
    run("ime_arrows_do_not_browse", focused + [action(20, "ai-test-ime", phase="start")] +
        press(25, "up") + [action(30, "ai-test-ime", phase="end")] + press(35, "up"), expect_drafts("", recent))

    run("new_chat_shares_history", seed + [action(16, "ai-new-chat")] + hover_click(20, "ai-input") +
        press(25, "up") + press(30, "up"), expect_drafts(recent, old))
    run("other_prefab_shares_history", seed + [action(16, "new-tab", path=str(panel.OTHER)),
        action(22, "ai-config")] + hover_click(26, "ai-input") + press(31, "up"), expect_drafts(recent))
    run("other_provider_shares_history", seed + [action(16, "ai-config", provider=1)] +
        hover_click(20, "ai-input") + press(25, "up"), expect_drafts(recent))
    run("busy_composer_can_recall", config + submit(4, old, complete=False) + hover_click(10, "ai-input") +
        press(15, "up"), lambda r: (expect_drafts(old)(r), check_busy(r)))

    image = OUT / "draft.png"
    image.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGB", (8, 8), "red").save(image)
    def attachment_check(report):
        expect_drafts(recent, "")(report)
        items = [item for rows in report["ai"]["attachments"].values() for item in rows]
        assert len(items) == 1 and items[0]["name"] == image.name, items
        assert history(report) == [old, recent]
        assert states(report)[-1]["skills"] == ["test-selected-skill"]
    run("attachments_and_skills_preserved", seed + [
        action(16, "ai-config", skills=["test-selected-skill"]),
        action(18, "drop-files", target="ai-input", paths=[str(image)])] + hover_click(22, "ai-input") +
        press(27, "up") + press(32, "down"), attachment_check)

    def exact_history(*expected):
        def check(report):
            assert history(report) == list(expected), history(report)
        return check
    run("records_only_submitted_text", seed + [action(16, "ai-test-text", role="你", text="追问回答或其它聊天文字"),
        action(18, "ai-prompt", text="未发送草稿")], exact_history(old, recent))
    run("duplicate_submissions_are_kept", seed + submit(16, recent), exact_history(old, recent, recent))
    run("synchronous_failure_is_not_recorded", seed + [action(16, "ai-config", exe=str(OUT / "missing.exe")),
        action(18, "ai-prompt", text="同步启动失败"), action(20, "ai-start")], exact_history(old, recent))
    run("asynchronous_failure_is_recorded", config + submit(4, old, complete=False) + [
        action(10, "ai-test-complete", success=False)], exact_history(old))
    run("image_only_submission_is_not_recorded", config + [
        action(4, "drop-files", target="ai-input", paths=[str(image)]), action(6, "ai-prompt", text=" \n\t"),
        action(8, "ai-test-begin"), action(11, "ai-test-complete")], exact_history())
    run("recalled_submission_resets_navigation", focused + press(20, "up") + [
        action(24, "ai-test-begin"), action(27, "ai-test-complete")] + press(31, "down") + press(36, "up"),
        lambda r: (expect_drafts(recent, "", recent)(r), exact_history(old, recent, recent)(r)))
    # Restoring a failed turn replaces a recalled draft via aiSetDraft and must
    # leave it in normal editing mode, rather than keeping a stale history index.
    run("failure_recovery_exits_browsing", config + submit(4, old) + submit(10, recent, complete=False) +
        hover_click(16, "ai-input") + press(20, "up") + press(25, "down") + [
        action(29, "ai-test-complete", success=False)] + press(34, "up"), expect_drafts(recent, "", recent))
    run("unfocused_input_does_not_browse", focused + hover_click(20, "ai-history") + press(25, "up"), expect_drafts(""))

    def state_path(name, values):
        path = OUT / (name + "_state.json")
        path.write_text(json.dumps({"ai": values}, ensure_ascii=False), encoding="utf-8")
        return path

    if not args.only or "persistence" in args.only:
        path = state_path("persistence", {})
        written = run("persistence_save", seed, exact_history(old, recent), state=path, required=True)
        assert written is not None
        saved = json.loads(path.read_text(encoding="utf-8"))
        assert saved["ai"]["inputHistory"] == [old, recent]
        run("persistence_restart", config + hover_click(6, "ai-input") + press(10, "up") + press(15, "up"),
            expect_drafts(recent, old), state=path)
        run("persistence_no_state", config + hover_click(6, "ai-input") + press(10, "up"),
            lambda r: (expect_drafts("")(r), exact_history()(r)), state=path, extra=("--no-state",))
        assert json.loads(path.read_text(encoding="utf-8"))["ai"]["inputHistory"] == [old, recent]

    for name, value in (("legacy", {}), ("invalid_type", {"inputHistory": 123}),
                        ("invalid_entries", {"inputHistory": [None, 7, " \r\n\t", old, {}, recent]})):
        path = state_path(name, value)
        expected = [old, recent] if name == "invalid_entries" else []
        run("load_" + name, config + hover_click(6, "ai-input") + press(10, "up"),
            lambda r, entries=expected: (exact_history(*entries)(r), expect_drafts(entries[-1] if entries else "")(r)),
            state=path)

    entries = [f"历史第 {index:03d} 条" for index in range(105)]
    path = state_path("limit", {"inputHistory": entries})
    def limit_check(report):
        assert history(report) == entries[-99:] + [recent], history(report)
        expect_drafts(recent)(report)
    run("load_and_submit_limit_100", config + submit(4, recent) + hover_click(10, "ai-input") + press(15, "up"),
        limit_check, state=path)
    print(f"All {count} AI input history checks passed.", flush=True)


def check_busy(report):
    assert report["ai"]["busy"]
    assert sum(message["role"] == "你" for rows in report["ai"]["histories"].values() for message in rows) == 1


if __name__ == "__main__":
    main()
