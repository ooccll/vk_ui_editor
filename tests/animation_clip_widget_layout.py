"""Regression test for AnimationClip transforms applied after Widget layout."""

import argparse
import base64
import json
import subprocess
import tempfile
from pathlib import Path

from PIL import Image


PNG_1X1 = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+a0eUAAAAASUVORK5CYII="
)


def write(path: Path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(value, bytes):
        path.write_bytes(value)
    else:
        path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def make_fixture(root: Path):
    project = root / "project"
    prefab = project / "assets" / "Prefab" / "WidgetAnimated.prefab"
    texture = project / "assets" / "Textures" / "pixel.png"
    texture_uuid = "20000000-0000-4000-8000-000000000001"
    sprite_uuid = "20000000-0000-4000-8000-000000000002"
    clip_uuid = "20000000-0000-4000-8000-000000000003"
    write(texture, PNG_1X1)
    write(texture.with_suffix(".png.meta"), {
        "uuid": texture_uuid,
        "importer": "texture",
        "type": "sprite",
        "subMetas": {"pixel": {"uuid": sprite_uuid, "importer": "sprite-frame",
                                  "rawTextureUuid": texture_uuid, "width": 1, "height": 1,
                                  "rawWidth": 1, "rawHeight": 1, "trimX": 0, "trimY": 0,
                                  "offsetX": 0, "offsetY": 0, "rotated": False}},
    })
    write(project / "assets" / "Animation" / "Move.anim", {
        "__type__": "cc.AnimationClip", "_name": "Move", "_duration": 1,
        "sample": 60, "speed": 1, "wrapMode": 1,
        "curveData": {"paths": {"Animated": {"props": {
            "x": [{"frame": 0, "value": 0}, {"frame": 1, "value": 100}],
        }}}}, "events": [],
    })
    write(project / "assets" / "Animation" / "Move.anim.meta",
          {"uuid": clip_uuid, "importer": "animation-clip"})
    trs = {"__type__": "TypedArray", "ctor": "Float64Array",
           "array": [0, 0, 0, 0, 0, 0, 1, 1, 1, 1]}
    write(prefab, [
        {"__type__": "cc.Prefab", "data": {"__id__": 1}},
        {"__type__": "cc.Node", "_name": "Root", "_active": True, "_trs": trs,
         "_contentSize": {"width": 400, "height": 200}, "_anchorPoint": {"x": .5, "y": .5},
         "_children": [{"__id__": 2}], "_components": [{"__id__": 5}]},
        {"__type__": "cc.Node", "_name": "Animated", "_active": True,
         "_parent": {"__id__": 1}, "_trs": trs, "_contentSize": {"width": 100, "height": 100},
         "_anchorPoint": {"x": .5, "y": .5}, "_children": [{"__id__": 3}],
         "_components": []},
        {"__type__": "cc.Node", "_name": "WidgetChild", "_active": True,
         "_parent": {"__id__": 2}, "_trs": {**trs, "array": [0, 0, 0, 0, 0, 0, 1, 1, 1, 1]},
         "_contentSize": {"width": 1, "height": 1}, "_anchorPoint": {"x": .5, "y": .5},
         "_children": [], "_components": [{"__id__": 4}, {"__id__": 6}]},
        {"__type__": "cc.Sprite", "node": {"__id__": 3}, "_enabled": True,
         "_spriteFrame": {"__uuid__": sprite_uuid}, "_sizeMode": 0},
        {"__type__": "cc.Animation", "node": {"__id__": 1}, "_enabled": True,
         "_defaultClip": {"__uuid__": clip_uuid}, "_clips": [{"__uuid__": clip_uuid}],
         "playOnLoad": False},
        {"__type__": "cc.Widget", "node": {"__id__": 3}, "_enabled": True,
         "alignMode": 1, "_target": {"__id__": 1}, "_alignFlags": 9,
         "_left": 50, "_right": 0, "_top": 50, "_bottom": 0,
         "_verticalCenter": 0, "_horizontalCenter": 0,
         "_isAbsLeft": True, "_isAbsRight": True, "_isAbsTop": True,
         "_isAbsBottom": True, "_isAbsHorizontalCenter": True,
         "_isAbsVerticalCenter": True},
    ])
    return prefab, clip_uuid


def alpha_bounds(path: Path):
    image = Image.open(path).convert("RGBA")
    points = [(x, y) for y in range(image.height) for x in range(image.width)
              if image.getpixel((x, y))[3] > 0]
    assert points, "fixture sprite did not render"
    return min(x for x, _ in points), max(x for x, _ in points)


def render(exe: Path, prefab: Path, clip: str, output: Path, time: float):
    result = subprocess.run([
        str(exe), "render", str(prefab), "--out", str(output), "--animation", clip,
        "--animation-time", str(time), "--canvas-w", "400", "--canvas-h", "200",
    ], capture_output=True, text=True, check=False)
    assert result.returncode == 0, result.stdout or result.stderr


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=Path("prefab_preview_c++.exe"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="prefab-animation-widget-") as temp:
        prefab, clip = make_fixture(Path(temp))
        first = Path(temp) / "first.png"
        last = Path(temp) / "last.png"
        render(args.exe.resolve(), prefab, clip, first, 0.0)
        render(args.exe.resolve(), prefab, clip, last, 1.0)
        first_x = alpha_bounds(first)[0]
        last_x = alpha_bounds(last)[0]
        assert last_x - first_x == 100, (first_x, last_x)
    print("PASS AnimationClip 位移在 Widget 布局后生效")


if __name__ == "__main__":
    main()
