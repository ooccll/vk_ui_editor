"""BMFont horizontal wrapping and overflow regression tests."""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import tempfile
import uuid
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

from layout_component_parity import fixture


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_EXE = ROOT / "prefab_preview_c++.exe"
FONT_UUID = str(uuid.UUID("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"))


def ref(index: int) -> dict:
    return {"__id__": index}


def node(name: str, children=(), components=(), size=(200, 100), position=(0, 0)) -> dict:
    return {
        "__type__": "cc.Node",
        "_name": name,
        "_objFlags": 0,
        "_children": [ref(i) for i in children],
        "_components": [ref(i) for i in components],
        "_active": True,
        "_opacity": 255,
        "_color": {"__type__": "cc.Color", "r": 255, "g": 255, "b": 255, "a": 255},
        "_contentSize": {"__type__": "cc.Size", "width": size[0], "height": size[1]},
        "_anchorPoint": {"__type__": "cc.Vec2", "x": 0.5, "y": 0.5},
        "_trs": {
            "__type__": "TypedArray",
            "ctor": "Float64Array",
            "array": [position[0], position[1], 0, 0, 0, 0, 1, 1, 1, 1],
        },
        "_eulerAngles": {"__type__": "cc.Vec3", "x": 0, "y": 0, "z": 0},
        "_skewX": 0,
        "_skewY": 0,
        "_is3DNode": False,
        "_groupIndex": 0,
        "groupIndex": 0,
        "_id": "",
    }


def label(owner: int, text: str, *, size=(48, 25), overflow=0, wrap=False) -> dict:
    return {
        "__type__": "cc.Label",
        "_name": "",
        "_objFlags": 0,
        "node": ref(owner),
        "_enabled": True,
        "_string": text,
        "_N$string": text,
        "_fontSize": 16,
        "_lineHeight": 20,
        "_enableWrapText": wrap,
        "_isSystemFontUsed": False,
        "_N$file": {"__uuid__": FONT_UUID},
        "_spacingX": 0,
        "_N$horizontalAlign": 0,
        "_N$verticalAlign": 0,
        "_N$overflow": overflow,
        "_N$cacheMode": 0,
        "_styleFlags": 0,
        "_id": "",
    }


def prefab(text: str, *, size=(48, 25), overflow=0, wrap=False) -> list[dict]:
    return [
        {"__type__": "cc.Prefab", "data": ref(1)},
        node("Root", children=(2,), size=(200, 100)),
        node("Label", components=(3,), size=size),
        label(2, text, size=size, overflow=overflow, wrap=wrap),
    ]


def make_fixture(dx=False) -> tuple[Path, Path]:
    temp = Path(tempfile.mkdtemp(prefix="bmfont_wrap_"))
    project = temp / ("Tools/CocosCreator/project_hd" if dx else "project")
    fonts = project / "assets" / "Fonts"
    prefabs = project / "assets" / ("Fixtures" if dx else "Prefab")
    fonts.mkdir(parents=True)
    prefabs.mkdir(parents=True)
    if dx:
        (project / "project.json").write_text('{"version":"2.4.9","ui_solution":"hd"}', encoding="utf-8")

    atlas = Image.new("RGBA", (64, 32), (0, 0, 0, 0))
    draw = ImageDraw.Draw(atlas)
    draw.rectangle((0, 0, 15, 15), fill=(255, 0, 0, 255))
    draw.rectangle((16, 0, 31, 15), fill=(0, 255, 0, 255))
    draw.rectangle((32, 0, 47, 15), fill=(0, 0, 255, 255))
    atlas.save(fonts / "Test.png")
    (fonts / "Test.fnt").write_text(
        "\n".join(
            [
                'info face="Test" size=16',
                "common lineHeight=20 base=16 scaleW=64 scaleH=32 pages=1",
                'page id=0 file="Test.png"',
                "chars count=3",
                "char id=65 x=0 y=0 width=16 height=16 xoffset=0 yoffset=0 xadvance=16 page=0",
                "char id=66 x=16 y=0 width=16 height=16 xoffset=0 yoffset=0 xadvance=16 page=0",
                "char id=67 x=32 y=0 width=16 height=16 xoffset=0 yoffset=0 xadvance=16 page=0",
            ]
        )
        + "\n",
        encoding="utf-8",
    )
    (fonts / "Test.fnt.meta").write_text(
        json.dumps({"uuid": FONT_UUID, "importer": "bitmap-font"}), encoding="utf-8"
    )
    return temp, prefabs


def run_render(exe: Path, prefab_path: Path, output: Path) -> None:
    proc = subprocess.run(
        [str(exe), "render", str(prefab_path), "--out", str(output), "--background"],
        capture_output=True,
        timeout=60,
    )
    if proc.returncode != 0:
        raise AssertionError(proc.stderr.decode("utf-8", "replace"))


def color_bounds(path: Path, color: tuple[int, int, int]) -> tuple[int, int, int, int] | None:
    image = np.array(Image.open(path).convert("RGBA"))
    mask = np.all(image[:, :, :3] == color, axis=2)
    ys, xs = np.where(mask)
    if len(xs) == 0:
        return None
    return int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())


def find_layer(layers: list[dict], name: str) -> dict | None:
    for layer in layers:
        if layer.get("name") == name:
            return layer
        found = find_layer(layer.get("children", []), name)
        if found is not None:
            return found
    return None


def run_manifest(exe: Path, prefab_path: Path) -> dict:
    proc = subprocess.run(
        [str(exe), "manifest", "--skeleton-only", str(prefab_path)],
        capture_output=True,
        timeout=60,
    )
    if proc.returncode != 0:
        raise AssertionError(proc.stderr.decode("utf-8", "replace"))
    return json.loads(proc.stdout.decode("utf-8"))


def test_dx_inline(exe: Path) -> None:
    temp, prefabs = make_fixture(dx=True)
    try:
        data = fixture(4, width=100, children=[("Block", 0, 0, 45, 16), ("Label", 0, 0, 20, 20)])
        data[3]["_components"] = [ref(len(data))]
        data[-1]["_N$spacingY"] = 8
        data.append({**label(3, "ABC"), "_spacingX": 4.5})
        prefab_path = prefabs / "inline.prefab"
        prefab_path.write_text(json.dumps(data), encoding="utf-8")
        output = temp / "inline.png"
        run_render(exe, prefab_path, output)
        red = color_bounds(output, (255, 0, 0))
        green = color_bounds(output, (0, 255, 0))
        blue = color_bounds(output, (0, 0, 255))
        assert red and green and blue
        assert red[0] - green[0] == 50 and green[1] - red[1] == 28, (red, green)
        assert blue[0] - green[0] == 20 and blue[1] == green[1], (green, blue)
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=DEFAULT_EXE)
    args = parser.parse_args()

    temp, prefabs = make_fixture()
    try:
        wrap_prefab = prefabs / "wrap.prefab"
        wrap_prefab.write_text(json.dumps(prefab("ABC", size=(32, 100), overflow=3, wrap=True)), encoding="utf-8")
        wrap_png = temp / "wrap.png"
        run_render(args.exe, wrap_prefab, wrap_png)
        red = color_bounds(wrap_png, (255, 0, 0))
        green = color_bounds(wrap_png, (0, 255, 0))
        blue = color_bounds(wrap_png, (0, 0, 255))
        assert red and green and blue
        assert red[1] == green[1] and blue[1] - red[1] == 20, (red, green, blue)

        newline_prefab = prefabs / "newline.prefab"
        newline_prefab.write_text(json.dumps(prefab("A\nB", size=(48, 40))), encoding="utf-8")
        newline_png = temp / "newline.png"
        run_render(args.exe, newline_prefab, newline_png)
        red = color_bounds(newline_png, (255, 0, 0))
        green = color_bounds(newline_png, (0, 255, 0))
        assert red and green and green[1] - red[1] == 20, (red, green)

        clamp_prefab = prefabs / "clamp.prefab"
        clamp_prefab.write_text(json.dumps(prefab("ABC", size=(20, 20), overflow=1)), encoding="utf-8")
        clamp_png = temp / "clamp.png"
        run_render(args.exe, clamp_prefab, clamp_png)
        red = color_bounds(clamp_png, (255, 0, 0))
        green = color_bounds(clamp_png, (0, 255, 0))
        blue = color_bounds(clamp_png, (0, 0, 255))
        assert red and green and blue is None
        assert red[2] - red[0] == 15 and green[2] - green[0] < 15, (red, green)

        shrink_prefab = prefabs / "shrink.prefab"
        shrink_prefab.write_text(
            json.dumps(prefab("ABC", size=(24, 20), overflow=2)), encoding="utf-8"
        )
        shrink_png = temp / "shrink.png"
        run_render(args.exe, shrink_prefab, shrink_png)
        red = color_bounds(shrink_png, (255, 0, 0))
        green = color_bounds(shrink_png, (0, 255, 0))
        blue = color_bounds(shrink_png, (0, 0, 255))
        assert red and green and blue
        assert red[2] - red[0] <= 7 and green[2] - green[0] <= 7
        assert red[1] == green[1] == blue[1], (red, green, blue)

        resize_prefab = prefabs / "resize_height.prefab"
        resize_prefab.write_text(
            json.dumps(prefab("ABC", size=(32, 10), overflow=3, wrap=True)), encoding="utf-8"
        )
        manifest = run_manifest(args.exe, resize_prefab)
        layer = find_layer(manifest["layers"], "Label")
        assert layer is not None
        assert layer["bounds"]["height"] == 40, layer
    finally:
        shutil.rmtree(temp, ignore_errors=True)

    test_dx_inline(args.exe)
    print("[OK] BMFont 换行、显式换行、CLAMP、RESIZE_HEIGHT 和 DX Layout Wrap 通过")


if __name__ == "__main__":
    main()
