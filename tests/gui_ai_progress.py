"""AI progress UI with virtual elapsed time and actual host tool dispatch."""
import argparse
import json
import os
from pathlib import Path
import gui_ai_panel as panel
import gui_workspace_tabs as tabs
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_progress"
action, call = panel.action, panel.call


def expect(condition, message=""):
    assert condition, message


def states(report):
    return [e["ai"]["progress"] for e in report["events"] if e["op"] == "ai-test-state"]


def event(frame, phase=None, **kwargs):
    return action(frame, "ai-test-progress-event", payload={"phase": phase} if phase else kwargs.pop("payload", {}), **kwargs)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--case", default="")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")
    panel.OUT = tabs.OUT = OUT
    panel.PREFABS = OUT / "中文进度工程/assets/Prefab"
    panel.WORKING, panel.OTHER = panel.PREFABS / "Working.prefab", panel.PREFABS / "Other.prefab"
    tabs.reset_files = panel.reset_files
    count = 0

    def run(name, actions, verify, frames=42, scale=1):
        nonlocal count
        if args.case and args.case not in name:
            return
        report = tabs.run(args.exe, name, actions, frames=frames, scale=scale, root=panel.PREFABS, source=panel.WORKING)
        expect(json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture())
        verify(report); count += 1

    seed = [action(2, "ai-config"), action(4, "ai-test-begin")]
    run("connect_wait_stale_and_silence", seed + [action(5, "ai-test-state"), event(7, "waiting_ai"),
        action(9, "ai-test-clock", advanceMs=35000), action(11, "ai-test-state"),
        event(13, "connecting", turnId="retired"), action(15, "ai-test-state")],
        lambda r: expect(states(r)[0]["phase"] == "连接中" and states(r)[1]["phase"] == "等待 AI 响应" and
            states(r)[1]["stalled"] and states(r)[2]["lastActivityAt"] == states(r)[1]["lastActivityAt"] and "ai-stop" in r["controls"]))

    run("reply_and_fast_tool_completion", seed + [event(6, kind="text", text="开始说明"), action(8, "ai-test-state"),
        call(10, "get_tree"), event(12, payload={"tool": "prefab_get_tree", "state": "running"}), event(13, "connecting"), action(14, "ai-test-state")],
        lambda r: expect(states(r)[0]["phase"] == "正在回复" and states(r)[1]["phase"] == "等待 AI 响应" and
            states(r)[1]["document"] == "最近处理：Working.prefab" and "已完成" in states(r)[1]["activity"]))

    def waits(r):
        first, second = states(r)
        expect(first["phase"] == second["phase"] == "等待回答")
        expect(45000 <= first["humanWaitMs"] < 55000 and 15000 <= second["currentWaitMs"] < 25000)
        final = r["ai"]["progress"]
        expect(60000 <= final["humanWaitMs"] < 70000 and 90000 <= final["totalMs"] < 100000)
        expect(final["frozen"] and final["phase"] == "已停止" and not first["stalled"])
        expect(abs(final["totalMs"] - r["ai"]["performance"]["session"]["totalMs"]) < .01)
        expect(any("总耗时" in m["text"] and "其中等待" not in m["text"] for rows in r["ai"]["histories"].values() for m in rows))
    run("multiple_questions_accumulate_wait_and_cancel", seed + [call(6, "ask_user", question="选择标题", options=["背包"]),
        action(8, "ai-test-clock", advanceMs=45000), event(10, "connecting"), action(12, "ai-test-state"),
        action(14, "ai-answer", text="背包"), action(16, "ai-test-clock", advanceMs=30000),
        call(18, "ask_user", question="选择颜色", options=["白色"]), action(20, "ai-test-clock", advanceMs=15000),
        action(22, "ai-test-state"), action(24, "ai-test-end")], waits)

    approval = [action(2, "ai-config", permission=1), action(4, "ai-test-begin"), panel.edit(6, "确认后修改"),
        action(8, "ai-test-clock", advanceMs=20000), action(10, "ai-test-state"), action(12, "ai-approve", allow=True),
        action(14, "ai-test-complete")]
    run("approval_wait_and_finish_summary", approval, lambda r: expect(states(r)[0]["phase"] == "等待确认" and
        r["ai"]["progress"]["humanWaitMs"] >= 20000 and r["document"][2]["_string"] == "确认后修改"))

    pending = call(8, "search_resources", query="AI", type="cc.SpriteFrame"); pending["bridge"] = True
    run("resource_poll_does_not_fake_activity", seed + [action(6, "ai-test-resource-delay", ms=60000), pending,
        action(12, "ai-test-state"), action(14, "ai-test-clock", advanceMs=35000), action(20, "ai-test-state")],
        lambda r: expect(states(r)[0]["phase"] == states(r)[1]["phase"] == "读取资源" and
            states(r)[0]["lastActivityAt"] == states(r)[1]["lastActivityAt"] and states(r)[1]["stalled"]))
    run("resource_loading_text_is_activity", seed + [action(6, "ai-test-resource-delay", ms=60000), pending,
        action(14, "ai-test-clock", advanceMs=35000), action(16, "ai-test-state"),
        event(18, kind="text", text="加载过程中收到的新说明"), action(20, "ai-test-state")],
        lambda r: expect(states(r)[0]["stalled"] and not states(r)[1]["stalled"] and
            states(r)[1]["phase"] == "读取资源" and states(r)[1]["lastActivityAt"] > states(r)[0]["lastActivityAt"]))

    short_pending = call(8, "search_resources", query="AI", type="cc.SpriteFrame"); short_pending["bridge"] = True
    run("resource_completes_to_waiting_ai", seed + [action(6, "ai-test-resource-delay", ms=60), short_pending],
        lambda r: expect(r["ai"]["progress"]["phase"] == "等待 AI 响应" and not r["ai"]["progress"]["hostActive"]), frames=90)

    finished_edit = panel.edit(6, "编辑完成"); finished_edit["args"]["finishEditing"] = True
    run("finishing_does_not_relock_or_accept_late_status", seed + [finished_edit, action(7, "ai-test-verify"), call(8, "finish_editing"), action(9, "ai-test-state"),
        event(10, "connecting"), event(12, kind="text", text="迟到回复"), action(14, "ai-test-state"),
        action(16, "set", id=2, path="/_string", value="手工修改"), action(18, "ai-test-complete")],
        lambda r: expect(all(s["phase"] == "正在结束本轮" for s in states(r)) and r["document"][2]["_string"] == "手工修改"))

    run("other_conversation_displays_active_task", seed + [event(6, "waiting_ai"), action(8, "ai-new-chat"),
        action(10, "ai-test-clock", advanceMs=62000)], lambda r: expect("ai-view-task" in r["controls"] and
            62000 <= r["ai"]["progress"]["totalMs"] < 72000 and len(r["ai"]["histories"]) == 2))
    run("view_active_task_button", seed + [event(6, "waiting_ai"), action(8, "ai-new-chat")] + hover_click(13, "ai-view-task"),
        lambda r: expect("ai-view-task" not in r["controls"] and "ai-progress" in r["controls"]))

    background = seed + [call(f, "search_resources", query="Other", type="cc.Prefab") for f in (8, 20, 32)] + [
        call(44, "open_document", path=str(panel.OTHER)), call(64, "wait_document", requestId="open:" + panel.workspace_key(panel.OTHER)),
        call(82, "wait_document", requestId="open:" + panel.workspace_key(panel.OTHER))]
    secondary = call(88, "get_context"); secondary["documentTab"] = 2
    run("secondary_document_is_not_active_tab", background + [secondary, action(92, "ai-test-state")],
        lambda r: expect(r["activeWorkspace"] == 1 and r["ai"]["progress"]["document"].endswith("Other.prefab")), frames=105)

    def layout(r):
        controls = r["controls"]; p = controls["ai-progress"]; composer = controls["ai-composer"]
        expect("ai-progress-document" not in controls and "ai-progress-activity" not in controls)
        expect(r["ai"]["progress"]["stage"].startswith("已耗时 "))
        expect(p == controls["ai-progress-stage"])
        expect(p[3] <= controls["ai-history"][1] and p[3] < composer[1])
        expect(controls["ai-input"][3] <= composer[3] and controls["ai-stop"][3] <= composer[3])
    for scale in (1, 1.5, 2):
        for width in (160, 320):
            run(f"layout_{scale}_{width}", seed + [action(5, "list-panel", width=width),
                action(6, "drop-files", target="ai-input", paths=[str(panel.PREFABS.parent / "Texture/AI 测试资源.png")]),
                call(8, "ask_user", question="请回答", options=["确定"]), action(10, "ai-test-clock", advanceMs=3600000)], layout, scale=scale)
    print(f"All {count} AI progress GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
