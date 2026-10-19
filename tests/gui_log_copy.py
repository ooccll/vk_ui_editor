"""Log panel Ctrl+C: a read-only input box owns the keyboard, so the selection is copied, not the node.

只读输入框（ImGui 1.92）不置 io.WantTextInput，历史实现因此让全局 Ctrl+C 抢走了日志框的复制，
剪贴板里变成选中节点名。这里用真实帧驱动复现：点进日志框 -> Ctrl+A -> Ctrl+C，断言复制到的是
日志整段文字而不是节点名。
"""
import argparse
import json
import os
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture
from gui_list_view import hover_click
from gui_workspace_tabs import key

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_log_copy"
PREFABS = OUT / "project" / "assets" / "Prefab"
SOURCE = PREFABS / "LogCopy.prefab"

NODE_LINE = "[Clipboard] copied node name: Root"


def inspect_node(frame, node_id=1):
    return [{"frame": frame, "op": "inspect", "id": node_id}]


def copy_node(frame):
    # 与 gui_list_typing 的 copy_selected 同口径：Ctrl 与 C 同帧按下，下一帧抬起。
    return key(frame, "ctrl") + key(frame, "c")


def run(exe, name, actions=(), focus=3, frames=28):
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    original = {path: path.read_bytes() for path in PREFABS.rglob("*.prefab")}
    environment = os.environ.copy()
    environment["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(OUT / "node_clipboard.json")
    environment["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(OUT / "bridge")
    result = subprocess.run([
        str(exe), "--prefab-root", str(PREFABS), "--open", str(SOURCE),
        "--no-state", "--no-auto-index", "--ui-scale", "1", "--focus", str(focus),
        "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
        "--edit-script", str(script), "--edit-report", str(report),
    ], env=environment, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0 and report.exists(), (
        name, result.returncode, result.stdout.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in data["events"] if event.get("error")], (name, data["events"])
    assert all(path.read_bytes() == value for path, value in original.items()), name
    return data


def log_selection_actions(copy_frame):
    """先复制一次节点名（把 `[Clipboard] copied node name: Root` 写进日志），再点进日志框复制全选文字。"""
    return (inspect_node(2) + copy_node(copy_frame) + hover_click(copy_frame + 4, "log-text") +
            key(copy_frame + 8, "ctrl+a") + copy_node(copy_frame + 11))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    SOURCE.parent.mkdir(parents=True, exist_ok=True)
    SOURCE.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")

    tree = run(args.exe, "node_copy_from_tree", inspect_node(2) + copy_node(6), focus=3)
    assert tree["clipboard"] == "Root", tree["clipboard"]
    print("PASS node_copy_from_tree", flush=True)

    # 用户报的场景：焦点在节点树（复制过节点名），随后点进日志框选中文字按 Ctrl+C。
    for focus, name in ((3, "log_selection_wins_tree_focus"), (2, "log_selection_wins_canvas_focus")):
        report = run(args.exe, name, log_selection_actions(4), focus=focus)
        clipboard = report["clipboard"]
        assert clipboard != "Root" and NODE_LINE in clipboard, (name, clipboard)
        assert clipboard.count("\n") >= 1, (name, "应当复制到整段日志而不是单行", clipboard)
        print("PASS", name, flush=True)

    print("All log panel Ctrl+C checks passed.")


if __name__ == "__main__":
    main()
