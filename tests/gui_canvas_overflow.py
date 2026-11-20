"""Check canvas clipping in the displayed GUI, independently of the exported image."""
import argparse
import math
from pathlib import Path

from PIL import Image

import gui_workspace_tabs as tabs
from gui_ai_commands import action, command, values
from gui_gpu_preview import write
from gui_inspector_edit import node, ref


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_canvas_overflow"
PROJECT = OUT / "project"
SOURCE = PROJECT / "assets/Prefab/Overflow.prefab"
SPARSE = SOURCE.with_name("Sparse.prefab")
EMPTY = SOURCE.with_name("Empty.prefab")
WIDTH, HEIGHT = 240, 140
RED, GREEN = (207, 42, 71), (30, 178, 85)


def prepare():
    (PROJECT / "assets").mkdir(parents=True, exist_ok=True)
    for name, color in (("white", "white"), ("transparent", (0, 0, 0, 0))):
        texture = PROJECT / "assets" / (name + ".png")
        Image.new("RGBA", (8, 8), color).save(texture)
        write(texture.with_suffix(".png.meta"), {
            "uuid": name + "-texture", "importer": "texture",
            "subMetas": {name: {"uuid": name + "-frame", "rawTextureUuid": name + "-texture",
                                "width": 8, "height": 8, "rawWidth": 8, "rawHeight": 8}}
        })
    root = node("Root", children=(2, 4))
    root["_contentSize"].update(width=WIDTH, height=HEIGHT)
    oversized = node("Oversized", parent=1, components=(3,))
    oversized["_contentSize"].update(width=WIDTH + 50, height=HEIGHT + 50)
    oversized["_color"].update(zip(("r", "g", "b"), RED))
    mask = node("OutsideMask", parent=1, children=(6,), components=(5,))
    mask["_trs"]["array"][:2] = [175, -115]
    mask["_contentSize"].update(width=24, height=24)
    masked = node("MaskedSprite", parent=4, components=(7,))
    masked["_contentSize"].update(width=80, height=40)
    masked["_color"].update(zip(("r", "g", "b"), GREEN))

    def sprite(owner, frame="white-frame"):
        return {"__type__": "cc.Sprite", "node": ref(owner), "_enabled": True, "_sizeMode": 0,
                "_spriteFrame": {"__uuid__": frame}}

    write(SOURCE, [{"__type__": "cc.Prefab", "data": ref(1)}, root, oversized, sprite(2), mask,
                   {"__type__": "cc.Mask", "node": ref(4), "_type": 0, "_enabled": True},
                   masked, sprite(6)])
    root = node("Root", children=(2, 4, 6))
    root["_contentSize"].update(width=1600, height=900)
    sparse = [{"__type__": "cc.Prefab", "data": ref(1)}, root]
    for x, w, h, frame in ((-16_000, 512, 384, "white-frame"), (24_000, 3840, 2160, "white-frame"),
                           (80_000, 512, 384, "transparent-frame")):
        index = len(sparse)
        block = node(f"Block{x}", parent=1, components=(index + 1,))
        block["_trs"]["array"][:2] = [x, 120]
        block["_contentSize"].update(width=w, height=h)
        sparse.extend((block, sprite(index, frame)))
    write(SPARSE, sparse)
    write(EMPTY, [{"__type__": "cc.Prefab", "data": ref(1)}, node("EmptyRoot")])


def check(exe, backend, toggles):
    name = backend + ("_default", "_clipped", "_reopened")[toggles]
    export = PROJECT / (name + ".png")
    actions = [
        action(3, "ai-prompt", text="设置画布并导出截图"), action(4, "ai-test-begin"),
        command(6, "view.set", {"canvasWidth": WIDTH, "canvasHeight": HEIGHT, "fit": False,
                                 "zoom": 1, "panX": 0, "panY": 0, "background": toggles != 2,
                                 "cocosCanvas": True, "centerContent": False, "moveTool": False}),
        *tabs.click(10, "preview-display-options"), action(13, "layout-checkpoint"),
    ]
    for i in range(toggles):
        actions.extend(tabs.click(16 + 4 * i, "display-clip-to-canvas"))
    actions += tabs.key(24, "escape")
    if toggles == 2:
        # Put document point (-12, 40) under the center of the preview and click the overhang.
        actions += [action(27, "view", zoom=.75, x=(WIDTH / 2 + 50) * .75, y=(HEIGHT / 2 - 40) * .75),
                    *tabs.click(30, "preview-view"), action(33, "hover", target="preview-display-options")]
    actions += [command(35, "export.screenshot", {"path": str(export)}), action(38, "preview-checkpoint")]
    result = tabs.run(exe, name, actions, frames=41, root=SOURCE.parent, source=SOURCE,
                      reset=False, extra=("--preview-renderer", backend))
    assert all(v["ok"] for v in values(result)), values(result)
    checkpoint = next(e for e in result["events"] if e["op"] == "preview-checkpoint")
    assert checkpoint["renderer"] == backend, checkpoint
    clipped = toggles == 1
    assert result["previewState"]["clip_to_canvas"] is clipped and not result["dirty"]
    controls = next(e for e in result["events"] if e["op"] == "layout-checkpoint")["controls"]
    assert controls["preview-lua-widgets"][3] <= controls["display-clip-to-canvas"][1]
    assert controls["display-clip-to-canvas"][3] <= controls["preview-wireframe"][1]

    view = result["controls"]["preview-view"]
    zoom = result["zoom"]
    cx = (view[0] + view[2]) / 2 + result["pan"][0]
    cy = (view[1] + view[3]) / 2 + result["pan"][1]
    with Image.open(OUT / (name + ".png")) as shot:
        def pixel(x, y):
            sx = round(cx + (x - WIDTH / 2) * zoom)
            sy = round(cy + (y - HEIGHT / 2) * zoom)
            assert view[0] <= sx < view[2] and view[1] <= sy < view[3], (view, sx, sy)
            return shot.getpixel((sx, sy))[:3]

        empty = pixel(320, 120)
        assert pixel(80, 40) == RED
        for xy in [(-12, 40), (252, 40), (80, -12), (80, 152)]:
            assert pixel(*xy) == (empty if clipped else RED), (name, xy, pixel(*xy))
        assert pixel(295, 185) == (empty if clipped else GREEN)
        assert pixel(320, 185) == empty, "ancestor Mask must still clip its child"
    with Image.open(export) as png:
        assert png.size == (WIDTH, HEIGHT)
        assert png.convert("RGBA").getextrema() == tuple((c, c) for c in (*RED, 255))
    return empty


def check_fit(exe, backend, case, source, canvas, clipped, expected_bounds):
    name = f"{backend}_fit_{case}"
    actions = [action(2, "viewport-size", width=1200, height=820),
               action(3, "ai-prompt", text="设置预览"), action(4, "ai-test-begin"),
               command(6, "view.set", {"canvasWidth": canvas[0], "canvasHeight": canvas[1], "fit": False,
                                        "zoom": .75, "panX": 60, "panY": -47, "background": False,
                                        "cocosCanvas": True, "centerContent": False, "moveTool": False})]
    if clipped:
        actions += tabs.click(10, "preview-display-options") + tabs.click(14, "display-clip-to-canvas")
        actions += tabs.click(20, "preview-view")  # Dismiss the options popup before pressing the toolbar button.
    actions += tabs.click(28, "preview-zoom-reset")
    report = tabs.run(exe, name, actions, frames=34, root=source.parent, source=source,
                      reset=False, extra=("--preview-renderer", backend))
    assert all(v["ok"] for v in values(report)) and not report["dirty"], name
    assert report["renderer"] == backend and report["previewState"]["clip_to_canvas"] is clipped, name
    view_w, view_h = report["canvasSize"]
    left, top, right, bottom = expected_bounds   # document coordinates relative to design canvas center
    expected_zoom = min(4, min(view_w / (right - left), view_h / (bottom - top)) * .98)
    assert math.isclose(report["zoom"], expected_zoom, rel_tol=.004), (name, report["zoom"], expected_zoom)
    center_offset = ((left + right) / 2, (top + bottom) / 2)
    for pan, offset in zip(report["pan"], center_offset):
        assert abs(pan + offset * report["zoom"]) <= max(1, report["zoom"]), (name, report["pan"], center_offset)
    if case == "sparse":
        assert report["zoom"] < .05, report["zoom"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    tabs.OUT = OUT
    prepare()
    for backend in ("gpu", "cpu"):
        margins = [check(args.exe, backend, toggles) for toggles in range(3)]
        assert margins[0] == margins[1] == margins[2], "canvas background leaked into the margin"
        # Masked green contributes only its visible corner.
        check_fit(args.exe, backend, "overflow", SOURCE, (WIDTH, HEIGHT), False, (-145, -95, 187, 127))
        # On a 320x300 canvas only the right edge overflows. Clipping removes that extension.
        check_fit(args.exe, backend, "right_only", SOURCE, (320, 300), False, (-160, -150, 187, 150))
        check_fit(args.exe, backend, "clipped", SOURCE, (320, 300), True, (-160, -150, 160, 150))
        # A 4K block and a small block are visible. A more distant transparent sprite adds no extent.
        check_fit(args.exe, backend, "sparse", SPARSE, (1600, 900), False, (-16_256, -1200, 25_920, 960))
        check_fit(args.exe, backend, "empty_clipped", SPARSE, (1600, 900), True, (-800, -450, 800, 450))
        check_fit(args.exe, backend, "empty", EMPTY, (320, 300), False, (-160, -150, 160, 150))
    print("PASS four-sided overflow, masked off-canvas node, fit and centering, clipping and fixed-size export")


if __name__ == "__main__":
    main()

