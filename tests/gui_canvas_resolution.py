#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""验证画布尺寸即时生效、校验、预设和非持久化行为。"""

import argparse
import json
from pathlib import Path
import struct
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
            edit_number(start + 12, "preview-canvas-height", height))


def wheel_actions(ticks, shifted=False):
    """聚焦宽度输入框后滚轮调值，无需回车或点击确认。"""
    events = click(4, "preview-canvas-size") + click(8, "preview-canvas-width")
    if shifted:
        events += [{"frame": 11, "op": "key", "key": "shift", "down": True},
                   {"frame": 12, "op": "wheel", "ticks": ticks},
                   {"frame": 13, "op": "key", "key": "shift", "down": False}]
    else:
        events += [{"frame": 12, "op": "wheel", "ticks": ticks}]
    return events


def synchronous_renders(report):
    return next(view["synchronousRenders"] for view in report["workspaces"]
                if view["id"] == report["activeWorkspace"])


def assert_popup_open(report):
    assert "preview-canvas-width" in report["controls"]
    assert "preview-canvas-height" in report["controls"]
    assert "preview-canvas-apply" not in report["controls"]
    assert "preview-canvas-reset" not in report["controls"]


def png_size(path):
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", path
    return struct.unpack(">II", data[16:24])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path,
                        default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    prepare_fixture()

    baseline = run(args.exe, "baseline", frames=24)
    assert baseline["imageSize"] == [1600, 900], baseline
    assert baseline["controls"]["preview-canvas-size"]
    baseline_renders = synchronous_renders(baseline)

    changed = run(args.exe, "changed", actions=size_actions(1024, 768), frames=42)
    assert changed["imageSize"] == [1024, 768], changed
    assert "渲染 1024x768" in changed["status"], changed["status"]
    assert changed["dirty"] is False
    assert_popup_open(changed)

    tall = run(args.exe, "tall", actions=size_actions(800, 1200), frames=42)
    assert tall["imageSize"] == [800, 1200], tall

    wheeled = run(args.exe, "wheel", actions=wheel_actions(2), frames=34)
    assert wheeled["imageSize"] == [1602, 900], wheeled
    assert "渲染 1602x900" in wheeled["status"], wheeled["status"]

    wheeled_shift = run(args.exe, "wheel_shift", actions=wheel_actions(2, shifted=True), frames=34)
    assert wheeled_shift["imageSize"] == [1620, 900], wheeled_shift

    for target in ("preview-canvas-width", "preview-canvas-height"):
        for value in (0, -1, 100001):
            invalid = run(args.exe, f"invalid_{target}_{value}", actions=click(4, "preview-canvas-size") +
                          edit_number(8, target, value), frames=30)
            assert invalid["imageSize"] == [1600, 900], invalid
            assert synchronous_renders(invalid) == baseline_renders, invalid

    blank_actions = click(4, "preview-canvas-size") + click(8, "preview-canvas-width") + [
        {"frame": 10, "op": "key", "key": "ctrl+a", "down": True},
        {"frame": 11, "op": "key", "key": "ctrl+a", "down": False},
        {"frame": 12, "op": "key", "key": "backspace", "down": True},
        {"frame": 13, "op": "key", "key": "backspace", "down": False},
    ]
    blank = run(args.exe, "blank", actions=blank_actions, frames=30)
    assert blank["imageSize"] == [1600, 900], blank
    assert synchronous_renders(blank) == baseline_renders, blank
    recovered = run(args.exe, "blank_recovered", actions=blank_actions +
                    edit_number(18, "preview-canvas-width", 1280), frames=32)
    assert recovered["imageSize"] == [1280, 900], recovered
    recovered_pair = run(args.exe, "invalid_pair_recovered", actions=click(4, "preview-canvas-size") +
                         edit_number(8, "preview-canvas-width", 0) +
                         edit_number(16, "preview-canvas-height", 720) +
                         edit_number(24, "preview-canvas-width", 1280), frames=38)
    assert recovered_pair["imageSize"] == [1280, 720], recovered_pair
    assert synchronous_renders(recovered_pair) == baseline_renders + 1, recovered_pair

    for key, width, height in (("default", 1600, 900), ("16-9", 1920, 1080),
                               ("16-10", 1920, 1200), ("21-9", 2560, 1080),
                               ("4-3", 1600, 1200), ("5-4", 1280, 1024)):
        target = "preview-canvas-preset-" + key
        preset = run(args.exe, "preset_" + key, actions=click(4, "preview-canvas-size") +
                     click(8, target) + click(14, target), frames=30)
        assert preset["imageSize"] == [width, height], preset
        assert synchronous_renders(preset) == baseline_renders + (key != "default"), preset
        assert preset["dirty"] is False
        assert_popup_open(preset)

    typing = click(4, "preview-canvas-size") + edit_number(8, "preview-canvas-width", 1)
    for frame, digit in ((18, "9"), (24, "2"), (30, "0")):
        typing.append({"frame": frame, "op": "text", "value": digit})
    for frame in (15, 21, 27, 33):
        typing.append({"frame": frame, "op": "preview-save", "path": str(OUT / f"typing_{frame}.png")})
    typing.append({"frame": 35, "op": "tree-checkpoint"})
    typed = run(args.exe, "typing", actions=typing, frames=40)
    assert typed["imageSize"] == [1920, 900], typed
    assert synchronous_renders(typed) == baseline_renders + 4, typed
    assert [png_size(OUT / f"typing_{frame}.png") for frame in (15, 21, 27, 33)] == [
        (1, 900), (19, 900), (192, 900), (1920, 900)]
    assert next(event for event in typed["events"] if event["op"] == "tree-checkpoint")["textInputActive"]

    closed = run(args.exe, "closed_escape", actions=size_actions(1024, 768) + [
        {"frame": 26, "op": "key", "key": "escape", "down": True},
        {"frame": 27, "op": "key", "key": "escape", "down": False},
    ], frames=36)
    assert closed["imageSize"] == [1024, 768], closed
    assert "preview-canvas-width" not in closed["controls"], closed
    outside = run(args.exe, "closed_outside", actions=size_actions(1024, 768) +
                  click(26, "preview-canvas"), frames=36)
    assert outside["imageSize"] == [1024, 768], outside
    assert "preview-canvas-width" not in outside["controls"], outside
    reopened = run(args.exe, "reopened", actions=size_actions(1024, 768) +
                   click(26, "preview-canvas") + click(32, "preview-canvas-size"), frames=42)
    assert reopened["imageSize"] == [1024, 768], reopened
    assert_popup_open(reopened)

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
    print("PASS immediate preview canvas presets, typing, wheel, validation, closing and non-persistent session behavior")


if __name__ == "__main__":
    main()
