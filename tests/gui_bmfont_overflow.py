"""BMFont NONE must retain actual glyph pixels beyond its unchanged content box.

Uses opaque analytical glyphs, independently known extents and real GPU exports.
The shared harness also checks that bounds queries agree with those exports.
"""
import argparse
import copy
from pathlib import Path

from PIL import Image

import gui_ai_text_facts_regressions as facts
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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=facts.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    facts.TEXT_BACKEND = "native"
    facts.OUT = facts.ROOT / "tests/out/gui_bmfont_overflow"
    facts.PROJECT = facts.OUT / "project"
    facts.PREFABS = facts.PROJECT / "assets/Prefab"
    facts.setup()
    fonts = facts.PROJECT / "assets/Fonts"
    Image.new("RGBA", (128, 256), (255, 255, 255, 255)).save(fonts / "Test.png")
    (fonts / "Test.fnt").write_text(
        'info face="Overflow" size=32\n'
        'common lineHeight=32 base=26 scaleW=128 scaleH=256 pages=1 packed=0\n'
        'page id=0 file="Test.png"\nchars count=3\n'
        'char id=65 x=0 y=0 width=44 height=60 xoffset=0 yoffset=0 xadvance=44 page=0 chnl=15\n'
        'char id=66 x=44 y=0 width=60 height=80 xoffset=-20 yoffset=-30 xadvance=20 page=0 chnl=15\n'
        'char id=67 x=104 y=0 width=8 height=180 xoffset=0 yoffset=-90 xadvance=8 page=0 chnl=15\n',
        encoding="utf-8",
    )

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
