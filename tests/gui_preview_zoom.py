#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""验证 Ctrl+滚轮缩放时鼠标下的预览源坐标保持不变。"""

import argparse
import json
from pathlib import Path
import subprocess

from PIL import Image

from gui_inspector_edit import (
    INITIAL_SPRITE_UUID,
    SPRITE_UUID,
    TEXTURE_UUID,
    fixture,
)


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_preview_zoom"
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

    asset = PROJECT / "assets" / "PreviewSprite.png"
    Image.new("RGBA", (48, 32), (30, 180, 240, 255)).save(asset)
    asset.with_suffix(".png.meta").write_text(
        json.dumps(
            {
                "uuid": TEXTURE_UUID,
                "importer": "texture",
                "subMetas": {
                    "PreviewSprite": {
                        "uuid": SPRITE_UUID,
                        "rawTextureUuid": TEXTURE_UUID,
                        "width": 48,
                        "height": 32,
                        "rawWidth": 48,
                        "rawHeight": 32,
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
                        "width": 48,
                        "height": 32,
                        "rawWidth": 48,
                        "rawHeight": 32,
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


def run(exe: Path, name: str, point=None, ctrl_wheel=False):
    report = OUT / f"{name}.json"
    shot = OUT / f"{name}.png"
    args = [
        str(exe),
        "--prefab-root",
        str(PREFABS),
        "--open",
        str(WORKING),
        "--no-state",
        "--no-auto-index",
        "--ui-scale",
        "1",
        "--shot",
        str(shot),
        "--shot-frames",
        "6",
        "--edit-report",
        str(report),
    ]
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
    return result


def image_source_at(report, point):
    canvas = report["controls"]["preview-canvas"]
    cx = (canvas[0] + canvas[2]) / 2.0
    cy = (canvas[1] + canvas[3]) / 2.0
    width, height = report["imageSize"]
    zoom = report["zoom"]
    pan_x, pan_y = report["pan"]
    origin_x = cx + pan_x - width * zoom / 2.0
    origin_y = cy + pan_y - height * zoom / 2.0
    return ((point[0] - origin_x) / zoom, (point[1] - origin_y) / zoom)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--exe",
        type=Path,
        default=ROOT / "gui_imgui" / "build" / "prefab_gui_imgui.exe",
    )
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    prepare_fixture()

    baseline = run(args.exe, "baseline")
    canvas = baseline["controls"]["preview-canvas"]
    point = (
        round(canvas[0] + (canvas[2] - canvas[0]) * 0.25),
        round(canvas[1] + (canvas[3] - canvas[1]) * 0.35),
    )
    baseline = run(args.exe, "baseline_hover", point=point)
    zoomed = run(args.exe, "ctrl_wheel", point=point, ctrl_wheel=True)

    before = image_source_at(baseline, point)
    after = image_source_at(zoomed, point)
    assert abs(zoomed["zoom"] / baseline["zoom"] - 1.15) < 1e-5, zoomed
    assert max(abs(before[i] - after[i]) for i in range(2)) < 1e-3, (before, after)
    hover_doc = zoomed["previewHoverDoc"]
    assert max(abs(before[i] - hover_doc[i]) for i in range(2)) < 1e-3, (before, hover_doc)
    print(f"PASS Ctrl+滚轮锚点保持: point={point} source={before}")


if __name__ == "__main__":
    main()
