"""Node menu/keyboard paste, persistent shared history, and actual ImGui multi-selection."""
import argparse
import json
import os
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture, text_edit
from gui_list_view import hover_click
from gui_workspace_tabs import key

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_node_clipboard"
PREFABS = OUT / "工程/assets/Prefab"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    PREFABS.mkdir(parents=True, exist_ok=True)
    source = PREFABS / "来源.prefab"
    other = PREFABS / "目标.prefab"
    for path in (source, other):
        path.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")

    def prepare(name, actions, history=None, scale=1, frames=40, opening=source):
        directory = OUT / (history or name)
        directory.mkdir(parents=True, exist_ok=True)
        script, report = OUT / f"{name}_script.json", OUT / f"{name}.json"
        script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
        environment = os.environ.copy()
        environment["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(directory / "bridge")
        environment["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(directory / "unused.json")
        command = [str(args.exe), "--prefab-root", str(PREFABS), "--open", str(opening), "--no-state", "--no-auto-index",
                   "--ui-scale", str(scale), "--focus", "3", "--node-clipboard-file", str(directory / "history.json"),
                   "--shot", str(OUT / f"{name}.png"), "--shot-frames", str(frames),
                   "--edit-script", str(script), "--edit-report", str(report)]
        return command, environment, report

    def result(name, process, report):
        output = process.stdout.decode("utf-8", errors="replace")
        assert process.returncode == 0 and report.exists(), (name, process.returncode, output)
        data = json.loads(report.read_text(encoding="utf-8"))
        assert not [event for event in data["events"] if event.get("error")], (name, data["events"])
        assert not data["nodeClipboard"]["error"], (name, data["nodeClipboard"])
        print("PASS", name, flush=True)
        return data

    def run(name, actions, **kwargs):
        command, environment, report = prepare(name, actions, **kwargs)
        original = {path: path.read_bytes() for path in PREFABS.glob("*.prefab")}
        process = subprocess.run(command, env=environment, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
        data = result(name, process, report)
        if not any(action.get("op") == "save" for action in actions):
            assert all(path.read_bytes() == value for path, value in original.items()), name + ": source file changed"
        return data

    select = lambda frame, node: hover_click(frame, f"node:{node}")
    context = lambda frame, node: hover_click(frame, f"node:{node}", button=1)
    menu_copy = select(3, 8) + context(7, 8) + hover_click(11, "node-copy")
    copied = run("menu_copy", menu_copy)
    assert copied["clipboard"] == "Secondary" and len(copied["nodeClipboard"]["entries"]) == 1 and not copied["dirty"]
    shortcut = run("shortcut_copy", select(3, 8) + key(7, "ctrl+c"))
    menu_payload = json.loads((OUT / "menu_copy/bridge/prefab_preview_node.json").read_text(encoding="utf-8"))
    shortcut_payload = json.loads((OUT / "shortcut_copy/bridge/prefab_preview_node.json").read_text(encoding="utf-8"))
    assert menu_payload["objects"] == shortcut_payload["objects"] and shortcut["clipboard"] == "Secondary"

    paste_actions = menu_copy + context(16, 1) + hover_click(20, "node-paste")
    pasted = run("menu_paste", paste_actions)
    pasted_id = pasted["document"][1]["_children"][-1]["__id__"]
    assert len(pasted["document"][1]["_children"]) == 3 and pasted["document"][pasted_id]["_name"] == "Secondary"
    assert pasted["selected"] == 1 and pasted["dirty"] and not pasted["treeScrollPending"]
    repeated = run("shortcut_repeat", select(3, 8) + key(7, "ctrl+c") + select(11, 1) + key(15, "ctrl+v") + key(19, "ctrl+v"))
    assert len(repeated["document"][1]["_children"]) == 4 and repeated["selected"] == 1

    def multi_setup():
        return select(3, 8) + key(7, "ctrl+c") + select(11, 6) + key(15, "ctrl+c")

    seeded = run("history_seed", multi_setup(), history="shared")
    entries = seeded["nodeClipboard"]["entries"]
    assert [entry["name"] for entry in entries] == ["Hidden", "Secondary"]
    open_more = context(4, 1) + hover_click(8, "node-paste-more")
    choices = hover_click(13, "node-paste-choice:" + entries[0]["id"]) + hover_click(17, "node-paste-choice:" + entries[1]["id"])
    batch = run("multi_select", open_more + choices + hover_click(21, "node-paste-confirm"), history="shared")
    assert len(batch["document"][1]["_children"]) == 4 and batch["selected"] == 1
    assert [batch["document"][ref["__id__"]]["_name"] for ref in batch["document"][1]["_children"][-2:]] == ["Hidden", "Secondary"]
    cancelled = run("cancel_more", open_more + choices + hover_click(21, "node-paste-cancel"), history="shared")
    assert not cancelled["dirty"] and len(cancelled["document"][1]["_children"]) == 2
    escaped = run("escape_more", open_more + key(13, "escape"), history="shared")
    assert not escaped["dirty"] and "node-paste-confirm" not in escaped["controls"]

    bridge_file = OUT / "shared/bridge/prefab_preview_node.json"
    before = bridge_file.read_bytes()
    cleared = run("clear_keeps_latest", open_more + hover_click(13, "node-clipboard-clear") +
                  hover_click(17, "node-paste-cancel") + select(21, 1) + key(25, "ctrl+v"), history="shared")
    assert not cleared["nodeClipboard"]["entries"] and cleared["nodeClipboard"]["latest"] == "Hidden"
    assert len(cleared["document"][1]["_children"]) == 3 and bridge_file.read_bytes() == before
    bridge_file.unlink()
    restarted = run("restart_after_editor_paste", select(3, 1) + key(7, "ctrl+v"), history="shared")
    assert len(restarted["document"][1]["_children"]) == 3 and not restarted["nodeClipboard"]["entries"]

    updated = run("recopy_updates", select(3, 8) + key(7, "ctrl+c") + [
        {"frame": 11, "op": "set", "id": 9, "path": "/_string", "value": "未保存的新文本"}] + key(15, "ctrl+c") +
        select(19, 1) + key(23, "ctrl+v"))
    assert len(updated["nodeClipboard"]["entries"]) == 1
    copied_node = updated["document"][1]["_children"][-1]["__id__"]
    component = updated["document"][copied_node]["_components"][0]["__id__"]
    assert updated["document"][component]["_string"] == "未保存的新文本"
    cross = run("close_source_tab", select(3, 8) + key(7, "ctrl+c") + [
        {"frame": 11, "op": "new-tab", "path": str(other)}, {"frame": 17, "op": "close-tab", "tab": 1}] +
        select(22, 1) + key(26, "ctrl+v"), frames=46)
    assert len(cross["workspaces"]) == 1 and len(cross["document"][1]["_children"]) == 3
    saved = run("save_paste", paste_actions + [{"frame": 26, "op": "save"}])
    assert not saved["dirty"] and len(json.loads(source.read_text(encoding="utf-8"))[1]["_children"]) == 3
    source.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")

    text = run("text_input_keeps_paste", select(3, 8) + key(7, "ctrl+c") + [
        {"frame": 11, "op": "inspect", "id": 1}] + hover_click(15, "2:/_string") +
        key(19, "ctrl+a") + key(23, "ctrl+v") + hover_click(27, "back"))
    assert len(text["document"][1]["_children"]) == 2 and text["document"][2]["_string"] == "Secondary"
    blocked = run("invalid_draft_blocks_copy", [{"frame": 2, "op": "inspect", "id": 1}] +
                  text_edit(6, "1:/_opacity", "999", enter=False) + hover_click(15, "back") +
                  context(19, 1) + hover_click(23, "node-copy"))
    assert not blocked["nodeClipboard"]["entries"] and blocked["drafts"]
    ordinary = run("ordinary_text_keeps_node", select(3, 8) + key(7, "ctrl+c") + [
        {"frame": 11, "op": "inspect", "id": 1}] + text_edit(15, "2:/_string", "普通文字", enter=False) +
        key(22, "ctrl+a") + key(26, "ctrl+c") + hover_click(30, "back") + key(34, "ctrl+v"), frames=44)
    assert ordinary["clipboard"] == "普通文字" and len(ordinary["document"][1]["_children"]) == 3
    empty = run("empty_more", open_more)
    assert not empty["dirty"] and not empty["nodeClipboard"]["entries"] and "node-paste-confirm" in empty["controls"]

    for scale in (1, 1.5, 2):
        layout = run(f"popup_scale_{scale}", open_more, history="recopy_updates", scale=scale)
        primary, cancel = layout["controls"]["node-paste-confirm"], layout["controls"]["node-paste-cancel"]
        assert primary[2] < cancel[0] and abs(primary[1] - cancel[1]) < 1

    # Keep two GUI instances alive together. Recipient waits for donor's copy.
    donor_command, donor_env, donor_report = prepare("live_donor", select(3, 8) + key(7, "ctrl+c") +
        [{"frame": 12, "op": "wait", "ms": 3000}], history="live", frames=24)
    recipient_command, recipient_env, recipient_report = prepare("live_recipient", [{"frame": 2, "op": "wait", "ms": 1800}] +
        select(5, 1) + key(9, "ctrl+v"), history="live", opening=other, frames=24)
    donor = subprocess.Popen(donor_command, env=donor_env, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    recipient = subprocess.Popen(recipient_command, env=recipient_env, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    for name, process, report in (("live_donor", donor, donor_report), ("live_recipient", recipient, recipient_report)):
        output, _ = process.communicate(timeout=90)
        data = result(name, subprocess.CompletedProcess([], process.returncode, output), report)
        if name == "live_recipient":
            assert data["dirty"] and len(data["document"][1]["_children"]) == 3

    popup_seed = run("live_popup_seed", select(3, 8) + key(7, "ctrl+c"), history="live_popup")
    selected_id = next(entry["id"] for entry in popup_seed["nodeClipboard"]["entries"] if entry["node"] == 8)
    donor_command, donor_env, donor_report = prepare("popup_donor", [{"frame": 2, "op": "wait", "ms": 1400}] +
        select(5, 6) + key(9, "ctrl+c"), history="live_popup", frames=26)
    recipient_command, recipient_env, recipient_report = prepare("popup_recipient", open_more +
        hover_click(12, "node-paste-choice:" + selected_id) + [{"frame": 16, "op": "wait", "ms": 2100}] +
        hover_click(22, "node-paste-confirm"), history="live_popup", opening=other, frames=34)
    donor = subprocess.Popen(donor_command, env=donor_env, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    recipient = subprocess.Popen(recipient_command, env=recipient_env, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    for name, process, report in (("popup_donor", donor, donor_report), ("popup_recipient", recipient, recipient_report)):
        output, _ = process.communicate(timeout=90)
        data = result(name, subprocess.CompletedProcess([], process.returncode, output), report)
        if name == "popup_recipient":
            assert [entry["name"] for entry in data["nodeClipboard"]["entries"]] == ["Hidden", "Secondary"]
            pasted_id = data["document"][1]["_children"][-1]["__id__"]
            assert data["document"][pasted_id]["_name"] == "Secondary" and data["dirty"]
    print("All node clipboard GUI checks passed.", flush=True)


if __name__ == "__main__":
    main()
