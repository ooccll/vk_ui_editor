#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""验证预览画布分辨率可运行时调整且不会写入会话状态。"""

import argparse
import json
from pathlib import Path
import subprocess

from gui_inspector_edit import fixture


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_canvas_resolution"
PROJECT = OUT / "project"
PREFABS = PROJECT / "assets" / "Prefab"
WORKING = PREFABS / "Working.prefab"


def prepare_fixture():
    PREFABS.mkdir(parents=True, exist_ok=True)
    (PROJECT / "settings").mkdir(parents=True, exist_ok=True)
    (PROJECT / "settings" / "project.json").write_text(
        json.dumps({"group-list": ["default", "UI"]}), encoding="utf-8"
    )
    WORKING.write_text(json.dumps(fixture(), ensure_ascii=False, indent=2), encoding="utf-8")


def click(frame, target):
    return [{"frame": frame - 1, "op": "hover", "target": target},
            {"frame": frame, "op": "click", "target": target},
            {"frame": frame + 1, "op": "release", "target": target}]


def edit_number(frame, target, value):
    return click(frame, target) + [
        {"frame": frame + 2, "op": "key", "key": "ctrl+a", "down": True},
        {"frame": frame + 3, "op": "key", "key": "ctrl+a", "down": False},
        {"frame": frame + 4, "op": "text", "value": str(value)},
        {"frame": frame + 5, "op": "key", "key": "enter", "down": True},
        {"frame": frame + 6, "op": "key", "key": "enter", "down": False},
    ]


def run(exe, name, actions=(), frames=36, state=None, restore=False):
    OUT.mkdir(parents=True, exist_ok=True)
    report = OUT / f"{name}.json"
    script = OUT / f"{name}_script.json"
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    args = [str(exe), "--no-auto-index", "--ui-scale", "1", "--shot",
            str(OUT / f"{name}.png"), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)]
    if restore:
        args += ["--state-file", str(state)]
    else:
        args += ["--prefab-root", str(PREFABS), "--open", str(WORKING)]
        args += ["--state-file", str(state)] if state else ["--no-state"]
    process = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True,
                             encoding="utf-8", errors="replace", timeout=90)
    assert process.returncode == 0 and report.exists(), (name, process.returncode, process.stdout)
    result = json.loads(report.read_text(encoding="utf-8"))
    failures = [event for event in result["events"] if event["error"]]
    assert not failures, (name, failures)
    return result


def size_actions(width, height, start=4):
    return (click(start, "preview-canvas-size") +
            edit_number(start + 4, "preview-canvas-width", width) +
            edit_number(start + 12, "preview-canvas-height", height) +
            click(start + 20, "preview-canvas-apply"))


def wheel_actions(ticks, shifted=False):
    """聚焦宽度输入框后滚轮调值，Enter 提交再应用。"""
    events = click(4, "preview-canvas-size") + click(8, "preview-canvas-width")
    if shifted:
        events += [{"frame": 11, "op": "key", "key": "shift", "down": True},
                   {"frame": 12, "op": "wheel", "ticks": ticks},
                   {"frame": 13, "op": "key", "key": "shift", "down": False}]
    else:
        events += [{"frame": 12, "op": "wheel", "ticks": ticks}]
    return events + [{"frame": 15, "op": "key", "key": "enter", "down": True},
                     {"frame": 16, "op": "key", "key": "enter", "down": False}] + \
        click(20, "preview-canvas-apply")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path,
                        default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    prepare_fixture()

    baseline = run(args.exe, "baseline", frames=24)
    assert baseline["imageSize"] == [1600, 900], baseline
    assert baseline["controls"]["preview-canvas-size"]

    changed = run(args.exe, "changed", actions=size_actions(1024, 768), frames=42)
    assert changed["imageSize"] == [1024, 768], changed
    assert "渲染 1024x768" in changed["status"], changed["status"]
    assert changed["dirty"] is False

    tall = run(args.exe, "tall", actions=size_actions(800, 1200), frames=42)
    assert tall["imageSize"] == [800, 1200], tall

    wheeled = run(args.exe, "wheel", actions=wheel_actions(2), frames=34)
    assert wheeled["imageSize"] == [1602, 900], wheeled
    assert "渲染 1602x900" in wheeled["status"], wheeled["status"]

    wheeled_shift = run(args.exe, "wheel_shift", actions=wheel_actions(2, shifted=True), frames=34)
    assert wheeled_shift["imageSize"] == [1620, 900], wheeled_shift

    for value in (0, -1, 100001):
        invalid = run(args.exe, f"invalid_{value}", actions=click(4, "preview-canvas-size") +
                      edit_number(8, "preview-canvas-width", value) +
                      click(18, "preview-canvas-apply"), frames=30)
        assert invalid["imageSize"] == [1600, 900], invalid

    state = OUT / "session.json"
    state.unlink(missing_ok=True)
    saved = run(args.exe, "saved", actions=size_actions(1024, 768) +
                [{"frame": 32, "op": "save-session"}], frames=42, state=state)
    raw_state = json.loads(state.read_text(encoding="utf-8"))
    def contains_resolution_key(value):
        if isinstance(value, dict):
            if any(key in value for key in ("previewCanvasWidth", "previewCanvasHeight",
                                             "canvas_resolution", "canvas_width", "canvas_height")):
                return True
            return any(contains_resolution_key(item) for item in value.values())
        if isinstance(value, list):
            return any(contains_resolution_key(item) for item in value)
        return False
    assert not contains_resolution_key(raw_state), raw_state
    assert saved["imageSize"] == [1024, 768], saved

    restored = run(args.exe, "restored", frames=24, state=state, restore=True)
    assert restored["imageSize"] == [1600, 900], restored
    print("PASS runtime preview canvas resolution and non-persistent session behavior")


if __name__ == "__main__":
    main()
