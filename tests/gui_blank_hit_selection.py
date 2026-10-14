#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""画布空白可见节点命中开关与预览状态持久化回归测试。"""
import argparse
import json
import re
import subprocess
from pathlib import Path

import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_hidden_hit_selection"


def blank_fixture():
    data = ui.fixture()
    # Hidden 保持 active=false，Blank 是可见但没有 Sprite/Label 的空白节点。
    data[6]["_trs"]["array"][0] = 0
    data[6]["_trs"]["array"][1] = 0
    data.append(ui.node("Blank", parent=1, active=True))
    data[1]["_children"].append(ui.ref(13))
    return data


def run_hover(exe, prefab, state=None):
    args = [str(exe), "--prefab-root", str(prefab.parent), "--no-state", "--no-auto-index",
            "--ui-scale", "1", "--open", str(prefab), "--hover-batch", "1150,489",
            "--shot", str(OUT / "hover.png"), "--shot-frames", "5"]
    if state is not None:
        args[args.index("--open"):args.index("--open")] = ["--preview-state", json.dumps(state)]
    output = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding="utf-8", errors="replace", timeout=60)
    assert output.returncode == 0, output.stdout
    match = re.search(r"hover-batch screen=1150,489 doc=\S+ cands=(\d+) preferred=(.*)", output.stdout)
    assert match, output.stdout
    return int(match.group(1)), match.group(2).strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor.exe")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    prefab_root = OUT / "project" / "assets" / "Prefab"
    prefab_root.mkdir(parents=True, exist_ok=True)
    prefab = prefab_root / "Working.prefab"
    prefab.write_text(json.dumps(blank_fixture(), ensure_ascii=False, indent=2), encoding="utf-8")

    count, preferred = run_hover(args.exe, prefab)
    assert count == 1 and preferred == "Blank", (count, preferred)
    count, preferred = run_hover(args.exe, prefab, {"select_visible_only": True})
    assert count == 0 and preferred == "(none)", (count, preferred)

    state = OUT / "state.json"
    script = OUT / "toggle_script.json"
    script.write_text(json.dumps(
        ui.click(2, "preview-display-options") +
        ui.click(6, "preview-select-visible-only") +
        [{"frame": 10, "op": "save-session"}],
        ensure_ascii=False), encoding="utf-8")
    report = OUT / "toggle_report.json"
    output = subprocess.run([
        str(args.exe), "--prefab-root", str(prefab_root), "--state-file", str(state),
        "--no-auto-index", "--ui-scale", "1", "--open", str(prefab),
        "--edit-script", str(script), "--edit-report", str(report),
        "--shot", str(OUT / "toggle.png"), "--shot-frames", "14"],
        cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, encoding="utf-8", errors="replace", timeout=60)
    assert output.returncode == 0 and report.exists(), output.stdout
    assert not [event for event in json.loads(report.read_text(encoding="utf-8"))["events"]
                if event["error"]]
    saved = json.loads(state.read_text(encoding="utf-8"))
    assert saved["workspaces"][0]["preview"]["select_visible_only"] is True
    assert "preview-select-visible-only" in json.loads(report.read_text(encoding="utf-8"))["controls"]
    print("PASS blank visible hit selection, visible-content filter and state persistence")


if __name__ == "__main__":
    main()
