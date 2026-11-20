#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""验证预览缩放条、复位、分页恢复及 Ctrl+滚轮的光标锚点。"""

import argparse
import json
import math
from pathlib import Path
import subprocess

from PIL import Image

from gui_inspector_edit import (
    INITIAL_SPRITE_UUID,
    SPRITE_UUID,
    TEXTURE_UUID,
    fixture,
    node,
    ref,
)
from gui_workspace_tabs import key


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_preview_zoom"
PROJECT = OUT / "project"
PREFABS = PROJECT / "assets" / "Prefab"
WORKING = PREFABS / "Working.prefab"


def prepare_fixture(document=None, texture=None):
    PREFABS.mkdir(parents=True, exist_ok=True)
    (PROJECT / "settings").mkdir(parents=True, exist_ok=True)
    (PROJECT / "settings" / "project.json").write_text(
        json.dumps({"group-list": ["default", "UI"]}), encoding="utf-8"
    )
    WORKING.write_text(json.dumps(fixture() if document is None else document, ensure_ascii=False, indent=2),
                       encoding="utf-8")

    asset = PROJECT / "assets" / "PreviewSprite.png"
    if texture is None:
        texture = Image.new("RGBA", (48, 32), (30, 180, 240, 255))
    texture.save(asset)
    asset.with_suffix(".png.meta").write_text(
        json.dumps(
            {
                "uuid": TEXTURE_UUID,
                "importer": "texture",
                "subMetas": {
                    "PreviewSprite": {
                        "uuid": SPRITE_UUID,
                        "rawTextureUuid": TEXTURE_UUID,
                        "width": texture.width,
                        "height": texture.height,
                        "rawWidth": texture.width,
                        "rawHeight": texture.height,
                        "trimX": 0,
                        "trimY": 0,
                        "offsetX": 0,
                        "offsetY": 0,
                        "rotated": False,
                        "sprite": "PreviewSprite",
                    },
                    "InitialSprite": {
                        "uuid": INITIAL_SPRITE_UUID,
                        "rawTextureUuid": TEXTURE_UUID,
                        "width": texture.width,
                        "height": texture.height,
                        "rawWidth": texture.width,
                        "rawHeight": texture.height,
                        "trimX": 0,
                        "trimY": 0,
                        "offsetX": 0,
                        "offsetY": 0,
                        "rotated": False,
                        "sprite": "InitialSprite",
                    },
                },
            },
            ensure_ascii=False,
        ),
        encoding="utf-8",
    )


def run(exe: Path, name: str, point=None, ctrl_wheel=False, actions=(), scale=1,
        frames=24, source=WORKING, state=None, restore=False):
    report = OUT / f"{name}.json"
    shot = OUT / f"{name}.png"
    script = OUT / f"{name}_script.json"
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    original = WORKING.read_bytes()
    args = [
        str(exe),
        "--no-auto-index",
        "--ui-scale",
        str(scale),
        "--shot",
        str(shot),
        "--shot-frames",
        str(frames),
        "--edit-script",
        str(script),
        "--edit-report",
        str(report),
    ]
    if not restore:
        args += ["--prefab-root", str(PREFABS)]
        if source:
            args += ["--open", str(source)]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    if point is not None:
        args += ["--hover", f"{point[0]},{point[1]}"]
    if ctrl_wheel:
        args += ["--ctrl-wheel", "1"]
    proc = subprocess.run(
        args,
        cwd=ROOT,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=90,
    )
    if proc.returncode or not report.exists():
        raise AssertionError(f"{name}: GUI failed {proc.returncode}\n{proc.stdout}")
    result = json.loads(report.read_text(encoding="utf-8"))
    failures = [event for event in result["events"] if event["error"]]
    assert not failures, (name, failures)
    assert WORKING.read_bytes() == original and not result["dirty"], name
    print(f"PASS {name}", flush=True)
    return result


def preview_view(report):
    """图像变换的基准矩形：标尺内侧的视图区。

    preview-canvas 覆盖含标尺的整块画布，而图像以视图区居中/适配（见 main.cpp 的 viewPos），
    用它的中心换算图像坐标会与实现差 rulerSize/2。旧报告没有 preview-view 时退回 preview-canvas。
    """
    controls = report["controls"]
    return controls.get("preview-view", controls["preview-canvas"])


def image_source_at(report, point):
    canvas = preview_view(report)
    cx = (canvas[0] + canvas[2]) / 2.0
    cy = (canvas[1] + canvas[3]) / 2.0
    width, height = report["imageSize"]
    zoom = report["zoom"]
    pan_x, pan_y = report["pan"]
    origin_x = cx + pan_x - width * zoom / 2.0
    origin_y = cy + pan_y - height * zoom / 2.0
    return ((point[0] - origin_x) / zoom, (point[1] - origin_y) / zoom)


def click(frame, target, x=0.5):
    return [{"frame": frame - 1, "op": "hover", "target": target, "x": x},
            {"frame": frame, "op": "click", "target": target, "x": x},
            {"frame": frame + 1, "op": "release", "target": target, "x": x}]


def slider_input(value):
    return [{"frame": 2, "op": "key", "key": "ctrl", "down": True}] + click(4, "preview-zoom") + [
        {"frame": 6, "op": "key", "key": "ctrl", "down": False},
        {"frame": 7, "op": "key", "key": "ctrl+a", "down": True},
        {"frame": 8, "op": "key", "key": "ctrl+a", "down": False},
        {"frame": 9, "op": "text", "value": str(value)},
        {"frame": 10, "op": "key", "key": "enter", "down": True},
        {"frame": 11, "op": "key", "key": "enter", "down": False}]


def canvas_center(report):
    rect = preview_view(report)
    return ((rect[0] + rect[2]) / 2, (rect[1] + rect[3]) / 2)


def check_layout(report, wrapped=None, scale=1):
    controls = report["controls"]
    slider, reset = [controls[name] for name in ("preview-zoom", "preview-zoom-reset")]
    options = controls["preview-display-options"]
    canvas_size = controls["preview-canvas-size"]
    canvas = controls["preview-canvas"]
    assert "preview-zoom-label" not in controls, controls
    assert slider[0] >= canvas[0] - 1 and options[0] >= canvas[0] - 1 and canvas_size[0] >= canvas[0] - 1, controls
    assert math.isclose(reset[2], canvas[2], abs_tol=1), controls
    assert reset[2] - reset[0] <= 40 * scale + 1, controls
    assert slider[2] - slider[0] <= 130 * scale + 1, controls
    assert slider[3] < canvas[1] and reset[3] < canvas[1], controls
    assert math.isclose(slider[1], reset[1], abs_tol=1), controls
    assert "menu-export" in controls and "preview-output-directory" not in controls, controls
    actual_wrapped = slider[1] > options[3]
    if wrapped is not None:
        assert actual_wrapped == wrapped, controls
    wrapped = actual_wrapped
    if wrapped:
        assert slider[0] < slider[2] <= reset[0] < reset[2], controls
        assert options[2] <= canvas_size[0] < canvas_size[2] <= canvas[2] + 1, controls
        assert options[3] < slider[1], controls
    else:
        assert options[2] <= canvas_size[0] < canvas_size[2] <= slider[0] < slider[2] <= reset[0] < reset[2], controls
        assert math.isclose(slider[1], options[1], abs_tol=1), controls


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--exe",
        type=Path,
        default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe",
    )
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    # The only visible content is a 200×100 icon in the upper-left corner of the design canvas.
    texture = Image.new("RGBA", (1600, 900))
    icon_color = (30, 180, 240, 255)
    texture.paste(icon_color, (48, 32, 248, 132))
    root = node("ZoomSprite", components=(2,))
    root["_contentSize"].update(width=texture.width, height=texture.height)
    prepare_fixture([{"__type__": "cc.Prefab", "data": ref(1)}, root,
                     {"__type__": "cc.Sprite", "node": ref(1), "_enabled": True, "_sizeMode": 0,
                      "_spriteFrame": {"__uuid__": SPRITE_UUID}}], texture)

    def check_default_zoom(report):
        view_width, view_height = report["canvasSize"]
        width, height = report["imageSize"]
        fitted = min(4, min(view_width / width, view_height / height) * .98)
        assert math.isclose(report["zoom"], fitted, rel_tol=.002), (report["zoom"], fitted)
        assert report["pan"] == [0, 0], report["pan"]

    baseline = run(args.exe, "baseline", frames=6)
    check_layout(baseline, scale=1)
    canvas = preview_view(baseline)
    point = (
        round(canvas[0] + (canvas[2] - canvas[0]) * 0.25),
        round(canvas[1] + (canvas[3] - canvas[1]) * 0.35),
    )
    baseline = run(args.exe, "baseline_hover", point=point, frames=6)
    zoomed = run(args.exe, "ctrl_wheel", point=point, ctrl_wheel=True, frames=6)

    before = image_source_at(baseline, point)
    after = image_source_at(zoomed, point)
    assert abs(zoomed["zoom"] / baseline["zoom"] - 1.15) < 1e-5, zoomed
    assert max(abs(before[i] - after[i]) for i in range(2)) < 1e-3, (before, after)
    hover_doc = zoomed["previewHoverDoc"]
    assert max(abs(before[i] - hover_doc[i]) for i in range(2)) < 1e-3, (before, hover_doc)
    print(f"PASS Ctrl+滚轮锚点保持: point={point} source={before}")

    for name, x, expected in [("slider_min", 0.01, 0.05), ("slider_max", 0.99, 20.0)]:
        result = run(args.exe, name, actions=click(4, "preview-zoom", x))
        assert math.isclose(result["zoom"], expected, abs_tol=1e-5), result["zoom"]
        assert result["imageHash"] == baseline["imageHash"]
    for value, expected in [(250, 2.5), (0, 0.05), (2000, 20.0), (10000, 20.0)]:
        result = run(args.exe, f"slider_input_{value}", actions=slider_input(value))
        assert math.isclose(result["zoom"], expected, abs_tol=1e-5), result["zoom"]

    view = [{"frame": 2, "op": "view", "zoom": 0.75, "x": 37, "y": -23}]
    positioned = run(args.exe, "positioned", actions=view)
    drag = [{"frame": 3, "op": "hover", "target": "preview-zoom", "x": 0.25},
            {"frame": 4, "op": "click", "target": "preview-zoom", "x": 0.25},
            {"frame": 5, "op": "hover", "target": "preview-zoom", "x": 0.75},
            {"frame": 6, "op": "release", "target": "preview-zoom", "x": 0.75}]
    dragged = run(args.exe, "slider_drag", actions=view + drag)
    assert dragged["zoom"] > positioned["zoom"] and dragged["imageHash"] == baseline["imageHash"]
    assert max(abs(a - b) for a, b in zip(image_source_at(positioned, canvas_center(positioned)),
                                        image_source_at(dragged, canvas_center(dragged)))) < 1e-3
    reset = run(args.exe, "default_zoom", actions=view + drag + click(9, "preview-zoom-reset"))
    check_default_zoom(reset)
    assert reset["imageHash"] == baseline["imageHash"]
    cx, cy = canvas_center(reset)
    icon_x = round(cx + (148 - texture.width / 2) * reset["zoom"])
    icon_y = round(cy + (82 - texture.height / 2) * reset["zoom"])
    with Image.open(OUT / "default_zoom.png") as shot:
        assert shot.getpixel((icon_x, icon_y))[:3] == icon_color[:3]

    shortcut = run(args.exe, "default_zoom_shortcut", actions=view + click(5, "preview-view") + key(9, "shift+1"))
    check_default_zoom(shortcut)
    assert (shortcut["zoom"], shortcut["pan"]) == (reset["zoom"], reset["pan"])

    typing = run(args.exe, "default_zoom_search_input", actions=view + click(5, "search-query") +
                 key(9, "shift+1") + [{"frame": 9, "op": "text", "value": "!"}])
    assert typing["workspaces"][0]["search"] == "!"
    assert (typing["zoom"], typing["pan"]) == (positioned["zoom"], positioned["pan"])

    # Ctrl+滚轮修改视图后，Ctrl+单击滑条读取的百分比应是新的值。
    wheel_input = [{"frame": 3, "op": "key", "key": "ctrl", "down": True}] + click(5, "preview-zoom")
    wheel_input += [{"frame": 7, "op": "key", "key": "ctrl", "down": False},
                    {"frame": 8, "op": "key", "key": "ctrl+a", "down": True},
                    {"frame": 9, "op": "key", "key": "ctrl+a", "down": False},
                    {"frame": 10, "op": "key", "key": "ctrl", "down": True},
                    {"frame": 11, "op": "key", "key": "c", "down": True},
                    {"frame": 12, "op": "key", "key": "c", "down": False},
                    {"frame": 13, "op": "key", "key": "ctrl", "down": False}]
    synced = run(args.exe, "wheel_slider_sync", point=point, ctrl_wheel=True, actions=wheel_input)
    assert math.isclose(synced["zoom"], zoomed["zoom"], abs_tol=1e-5)
    assert math.isclose(float(synced["clipboard"]), zoomed["zoom"] * 100, abs_tol=0.5), synced["clipboard"]

    tab_actions = view + drag + [{"frame": 9, "op": "new-tab", "path": str(WORKING)},
                                {"frame": 12, "op": "view", "zoom": 0.5, "x": -5, "y": 8},
                                {"frame": 14, "op": "activate-tab", "tab": 1}]
    switched = run(args.exe, "tab_zoom_restore", actions=tab_actions)
    assert switched["activeWorkspace"] == 1 and math.isclose(switched["zoom"], dragged["zoom"], abs_tol=1e-5)
    assert switched["pan"] == dragged["pan"]
    state = OUT / "session.json"
    state.unlink(missing_ok=True)
    # The wide view fits by canvas height, the tall view fits by canvas width.
    saved = run(args.exe, "tab_reset_save", actions=tab_actions + click(17, "preview-zoom-reset") +
                [{"frame": 20, "op": "viewport-size", "width": 2050, "height": 480},
                 {"frame": 24, "op": "save-session"}], state=state, frames=28)
    check_default_zoom(saved)
    other = next(page for page in saved["workspaces"] if page["id"] == 2)
    assert other["zoom"] == 0.5 and other["pan"] == [-5, 8]
    restored = run(args.exe, "session_zoom_restore", state=state, restore=True,
                   actions=[{"frame": 12, "op": "viewport-size", "width": 1200, "height": 900}])
    check_default_zoom(restored)
    canvas_aspect = texture.width / texture.height
    assert saved["canvasSize"][0] / saved["canvasSize"][1] > canvas_aspect > restored["canvasSize"][0] / restored["canvasSize"][1]

    empty = run(args.exe, "empty", source=None)
    disabled = run(args.exe, "empty_disabled", source=None,
                   actions=click(4, "preview-zoom", 0.99) + click(8, "preview-zoom-reset") + key(12, "shift+1"))
    assert not disabled["current"] and disabled["zoom"] == empty["zoom"] and disabled["pan"] == empty["pan"]

    for scale in [1.5, 2]:
        result = run(args.exe, f"layout_{scale}", scale=scale)
        check_layout(result, scale=scale)
        reset = run(args.exe, f"default_zoom_{scale}", scale=scale,
                    actions=view + click(4, "preview-zoom-reset"))
        check_default_zoom(reset)
    narrow_actions = [{"frame": 2, "op": "list-panel", "width": 700},
                      {"frame": 3, "op": "panel", "width": 900}]
    narrow = run(args.exe, "layout_narrow", actions=narrow_actions)
    check_layout(narrow, wrapped=False, scale=1)
    compact = run(args.exe, "layout_compact", actions=narrow_actions +
                  [{"frame": 4, "op": "panel", "width": 1260}])
    check_layout(compact, wrapped=True, scale=1)
    slider = compact["controls"]["preview-zoom"]
    assert 70 <= slider[2] - slider[0] <= 130, slider
    # Pane widths are now clamped to preserve the 280px minimum canvas, so
    # requesting a still wider node pane must retain the compact single row.
    wrapped = run(args.exe, "layout_minimum", actions=narrow_actions +
                  [{"frame": 4, "op": "panel", "width": 1300}])
    check_layout(wrapped, wrapped=True, scale=1)
    print("PASS preview zoom controls, fit reset, tabs, session and DPI layouts", flush=True)


if __name__ == "__main__":
    main()
