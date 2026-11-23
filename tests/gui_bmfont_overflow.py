"""BMFont NONE must retain actual glyph pixels beyond its unchanged content box.

Uses opaque analytical glyphs, independently known extents and real GPU exports.
The shared harness also checks that bounds queries agree with those exports.
"""
import argparse
import copy
import json
import math
from pathlib import Path

from PIL import Image

import gui_ai_text_facts_regressions as facts
import gui_workspace_tabs as tabs
from gui_ai_commands import action, command, values
from gui_inspector_edit import ref


def fixture(text="A", size=32, box=(32, 32)):
    data = facts.fixture()
    data[2]["_contentSize"].update(width=box[0], height=box[1])
    data[3].update(_string=text, _fontSize=size, _lineHeight=32, _enableWrapText=True)
    data[3]["_N$string"] = text
    data[3]["_N$overflow"] = 0
    return data


def extent(alpha):
    box = alpha.point(lambda v: 255 if v >= 32 else 0).getbbox()
    assert box is not None
    return box[2] - box[0], box[3] - box[1]


def verify(exe, name, data, expected=None, tolerance=0):
    # The legacy hover measurement intentionally excludes ancestor masks; the
    # harness's bm_mask case checks the explicit clipped facts against pixels.
    _, alpha = facts.run(exe, "bm_mask" if name == "mask" else "bm_none_" + name, data)
    actual = extent(alpha)
    if expected is not None:
        assert all(abs(a - e) <= tolerance for a, e in zip(actual, expected)), (name, actual, expected)
        if tolerance == 0 and "\n" not in data[3]["_N$string"] and len(data[3]["_N$string"]) == 1:
            assert alpha.histogram()[255] == expected[0] * expected[1], (name, "missing glyph pixels")
    return alpha


def verify_overflow_fit(exe, backend):
    # A 32px control beyond the canvas paints 16 adjacent 44x60 glyphs and an offset shadow.
    data = fixture("A" * 16)
    data[2]["_trs"]["array"][0] = 2200
    data[3]["_N$horizontalAlign"] = data[3]["_N$verticalAlign"] = 0
    data[2]["_components"].append(ref(4))
    data.append({"__type__": "cc.LabelShadow", "node": ref(2), "_enabled": True, "_blur": 0,
                 "_offset": {"x": 48, "y": 20}, "_color": {"r": 255, "g": 255, "b": 255, "a": 255}})
    source = facts.PREFABS / "fit_overflow.prefab"
    source.write_text(json.dumps(data), encoding="utf-8")
    name = "fit_overflow_" + backend
    actions = [action(2, "viewport-size", width=1200, height=820),
               action(3, "ai-prompt", text="设置预览"), action(4, "ai-test-begin"),
               command(6, "view.set", {"background": False, "cocosCanvas": True,
                                       "centerContent": False, "moveTool": False})]
    report = tabs.run(exe, name, actions + tabs.click(12, "preview-zoom-reset"), frames=18,
                      reset=False, source=source, root=facts.PREFABS,
                      extra=("--preview-renderer", backend, "--preview-text-backend", "native"))
    assert report["renderer"] == backend and all(v["ok"] for v in values(report))
    zoom = report["zoom"]
    ink_w, ink_h = 704 + 48, 60 + 20
    with Image.open(tabs.OUT / (name + ".png")) as shot:
        view = shot.crop(tuple(round(v) for v in report["controls"]["preview-view"]))
        box = view.convert("L").point(lambda value: 255 if value >= 250 else 0).getbbox()
    assert box, name
    l, t, r, b = box
    assert abs(r - l - ink_w * zoom) < 3 and abs(b - t - ink_h * zoom) < 3, (name, box, zoom)
    # Only the right edge overflows. The left canvas edge and the rightmost shadow pixel
    # must sit at the two margins; the vertical center stays at the canvas center.
    canvas_w = report["imageSize"][0]
    canvas_left = view.width / 2 + report["pan"][0] - canvas_w * zoom / 2
    margin = view.width * .01
    assert math.isclose(canvas_left, margin, abs_tol=1), (name, canvas_left, margin)
    assert math.isclose(view.width - r, margin, abs_tol=2), (name, r, view.width, margin)
    assert abs(report["pan"][1]) < 1, (name, report["pan"])


def verify_vertical(exe):
    # 'x' is an 8x10 upright bitmap in a 32px em cell. Missing characters
    # occupy cells too; spacing and newlines independently move later glyphs.
    for backend in ("cpu", "gpu"):
        for direction in (0, 1):
            data = fixture("x\r\n?x")
            data[3].update(_writingMode=1, _columnDirection=direction,
                           _verticalColumnSpacing=8, _verticalCharacterSpacing=4)
            data[3]["_N$verticalAlign"] = 0
            result, alpha = facts.run(exe, f"bm_vertical_{backend}_{direction}", data, renderer=backend)
            metric = result["textMetrics"]["components"][0]
            assert metric["lineCount"] == 2 and metric["nodeSize"] == {"width": 72, "height": 68}
            pixels = alpha.point(lambda v: 255 if v >= 32 else 0)
            ink = pixels.crop(pixels.getbbox())
            assert ink.size == (48, 46)
            # The first glyph is top-right in RTL and top-left in LTR.
            first, second = (40, 0) if direction == 0 else (0, 40)
            assert ink.getpixel((first, 0)) and ink.getpixel((second, 36))
            assert not ink.getpixel((second, 0)) and not ink.getpixel((first, 36))
    for name, mode, box, count, size, node_size, ink_size in [
        ("resize", 5, (11, 64), 2, 32, (64, 64), (40, 42)),
        ("shrink", 2, (32, 48), 1, 16, (32, 48), (4, 37)),
    ]:
        data = fixture("xxx", box=box)
        data[3].update(_writingMode=1, _enableWrapText=False)
        data[3]["_N$overflow"] = mode
        result, alpha = facts.run(exe, f"bm_vertical_{name}", data)
        metric = result["textMetrics"]["components"][0]
        assert metric["lineCount"] == count and metric["actualFontSize"] == size
        assert metric["nodeSize"] == dict(zip(("width", "height"), node_size))
        assert extent(alpha) == ink_size


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=facts.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    facts.TEXT_BACKEND = "native"
    facts.OUT = facts.ROOT / "tests/out/gui_bmfont_overflow"
    facts.PROJECT = facts.OUT / "project"
    facts.PREFABS = facts.PROJECT / "assets/Prefab"
    tabs.OUT = facts.OUT
    facts.setup()
    fonts = facts.PROJECT / "assets/Fonts"
    Image.new("RGBA", (128, 256), (255, 255, 255, 255)).save(fonts / "Test.png")
    (fonts / "Test.fnt").write_text(
        'info face="Overflow" size=32\n'
        'common lineHeight=32 base=26 scaleW=128 scaleH=256 pages=1 packed=0\n'
        'page id=0 file="Test.png"\nchars count=4\n'
        'char id=65 x=0 y=0 width=44 height=60 xoffset=0 yoffset=0 xadvance=44 page=0 chnl=15\n'
        'char id=66 x=44 y=0 width=60 height=80 xoffset=-20 yoffset=-30 xadvance=20 page=0 chnl=15\n'
        'char id=67 x=104 y=0 width=8 height=180 xoffset=0 yoffset=-90 xadvance=8 page=0 chnl=15\n'
        'char id=120 x=112 y=0 width=8 height=10 xoffset=0 yoffset=0 xadvance=8 page=0 chnl=15\n',
        encoding="utf-8",
    )
    for backend in ("cpu", "gpu"):
        verify_overflow_fit(args.exe, backend)
    verify_vertical(args.exe)

    # Each alignment must retain exactly one opaque 44 x 60 glyph.
    for horizontal in range(3):
        for vertical in range(3):
            data = fixture()
            data[3]["_N$horizontalAlign"] = horizontal
            data[3]["_N$verticalAlign"] = vertical
            verify(args.exe, f"align_{horizontal}_{vertical}", data, (44, 60))

    verify(args.exe, "horizontal", fixture("AAA"), (132, 60))
    verify(args.exe, "negative_offsets", fixture("B"), (60, 80))
    verify(args.exe, "tall_narrow", fixture("C"), (8, 180))
    verify(args.exe, "multiline", fixture("A\nA"), (44, 92))
    data = fixture("A", size=38, box=(106.88, 32))
    small = verify(args.exe, "countdown_dimensions", data, (52, 71), tolerance=1)
    enlarged = copy.deepcopy(data)
    enlarged[2]["_contentSize"]["height"] = 128
    large = verify(args.exe, "larger_box", enlarged, (52, 71), tolerance=1)
    assert small.tobytes() == large.tobytes(), "expanding a centered box moved or recovered glyph pixels"

    data = fixture()
    data[2]["_trs"]["array"][7:9] = [2, 2]
    verify(args.exe, "scale2", data, (88, 120), tolerance=2)
    data = fixture()
    facts.rotate(data[2], 90)
    verify(args.exe, "rotate90", data, (60, 44), tolerance=1)
    data = fixture("B")
    data[1]["_trs"]["array"][7:9] = [-1.5, 2]
    facts.rotate(data[2], 90)
    verify(args.exe, "reflected", data, (120, 120), tolerance=2)

    # A real parent Mask still clips NONE. Other overflow modes retain their box.
    data = fixture("B")
    data[1]["_contentSize"].update(width=20, height=16)
    data[1]["_components"] = [ref(4)]
    data.append({"__type__": "cc.Mask", "node": ref(1), "_enabled": True, "_type": 0})
    masked = verify(args.exe, "mask", data)
    assert extent(masked)[0] <= 20 and extent(masked)[1] <= 16
    for mode in (1, 2, 3):
        data = fixture()
        data[3]["_N$overflow"] = mode
        data[3]["_enableWrapText"] = False
        clipped = verify(args.exe, f"mode_{mode}", data)
        assert extent(clipped)[0] <= 32 and extent(clipped)[1] <= 32

    print("All BMFont NONE overflow regressions passed.", flush=True)


if __name__ == "__main__":
    main()
