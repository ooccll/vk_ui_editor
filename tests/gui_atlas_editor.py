"""隔离验证 UIAtlas2 图集编辑器的文件操作和拖放入口。"""
import argparse
import json
import os
from pathlib import Path
import subprocess

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_atlas_editor"
# Keep the project root ASCII: Windows' filesystem locale conversion is exercised
# by the Chinese filenames below, while the project discovery path remains stable
# in JSON reports on machines whose active code page is not UTF-8.
GAME = OUT / "AtlasEditorProject"
PROJECT = GAME / "tools" / "CocosCreator" / "project"
PREFABS = PROJECT / "assets" / "Prefab"
ATLAS = PROJECT / "UIAtlas2"
EXTERNAL = OUT / "外部图片"


def image(path: Path, color, size=(13, 9)):
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", size, color).save(path)


def fixture():
    # Keep the tree small enough for deterministic thumbnail and directory order checks.
    for path in (PREFABS, ATLAS / "A" / "子目录", ATLAS / "B", ATLAS / "C",
                 ATLAS / "Bag" / "ChildTabIcon" / "Normal",
                 ATLAS / "Bag" / "ChildTabIcon" / "Selected",
                 EXTERNAL / "导入目录" / "子目录"):
        path.mkdir(parents=True, exist_ok=True)
    # One scrollable sibling subtree: its filtered view is what makes
    # 「双击清空过滤不移动目录树」可断言（行数超过一屏，居中定位才会真的滚动）。
    for index in range(40):
        (ATLAS / "Z滚动" / f"D{index:02d}").mkdir(parents=True, exist_ok=True)
    for path in ATLAS.rglob("*"):
        if path.is_file():
            path.unlink()
    for path in EXTERNAL.rglob("*"):
        if path.is_file():
            path.unlink()
    image(ATLAS / "A" / "图集根.png", (220, 50, 50, 255))
    image(ATLAS / "A" / "子目录" / "嵌套.png", (30, 80, 220, 255), (7, 11))
    image(ATLAS / "B" / "乙.png", (30, 180, 80, 255))
    image(ATLAS / "C" / "大图.png", (100, 80, 180, 255), (1600, 1200))
    image(EXTERNAL / "单张.png", (220, 170, 30, 255))
    image(EXTERNAL / "拖放.png", (110, 40, 180, 255))
    image(EXTERNAL / "导入目录" / "甲.png", (80, 80, 80, 255))
    image(EXTERNAL / "导入目录" / "子目录" / "乙.png", (150, 40, 120, 255))


def click(frame, target):
    # The editor test driver resolves controls after a hover frame.
    return [
        {"frame": frame - 1, "op": "hover", "target": target},
        {"frame": frame, "op": "click", "target": target},
        {"frame": frame + 1, "op": "release", "target": target},
    ]


def double_click(frame, target):
    return click(frame, target) + click(frame + 3, target)


def search_edit(frame, target, value):
    """Type into the actual search control before interacting with a result."""
    return click(frame, target) + [
        {"frame": frame + 2, "op": "key", "key": "ctrl+a", "down": True},
        {"frame": frame + 3, "op": "key", "key": "ctrl+a", "down": False},
        {"frame": frame + 4, "op": "text", "value": value},
    ]


def replace_active_text(frame, value):
    return [
        {"frame": frame, "op": "key", "key": "ctrl+a", "down": True},
        {"frame": frame + 1, "op": "key", "key": "ctrl+a", "down": False},
        {"frame": frame + 2, "op": "text", "value": value},
    ]


def press(frame, key):
    return [
        {"frame": frame, "op": "key", "key": key, "down": True},
        {"frame": frame + 1, "op": "key", "key": key, "down": False},
    ]


def modified_click(frame, target, modifier):
    return modified_click_combo(frame, target, (modifier,))


def modified_click_combo(frame, target, modifiers):
    return [
        {"frame": frame + index, "op": "key", "key": modifier, "down": True}
        for index, modifier in enumerate(modifiers)
    ] + [
        {"frame": frame + 1, "op": "hover", "target": target},
        {"frame": frame + 2, "op": "click", "target": target},
        {"frame": frame + 3, "op": "release", "target": target},
    ] + [
        {"frame": frame + 4 + index, "op": "key", "key": modifier, "down": False}
        for index, modifier in enumerate(modifiers)
    ]


def run(exe: Path, name: str, actions, frames=36, extra=(), project=None):
    project = project or PROJECT
    OUT.mkdir(parents=True, exist_ok=True)
    script = OUT / (name + "_script.json")
    report = OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    env = os.environ.copy()
    # Opening the browser only needs the project root; the packer is not started here.
    env["PREFAB_PREVIEW_ATLAS_TOOLS"] = str(project / "Tools")
    args = [str(exe), "--prefab-root", str(project / "assets" / "Prefab"), "--no-auto-index", "--no-state",
            "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)] + list(extra)
    process = subprocess.run(args, cwd=ROOT, env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, timeout=90)
    (OUT / (name + ".log")).write_bytes(process.stdout)
    assert process.returncode == 0 and report.exists(), (name, process.returncode,
        process.stdout.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    errors = [event for event in data["events"] if event["error"]]
    assert not errors, (name, errors)
    print("PASS", name, flush=True)
    return data


def state(report):
    atlas = report["atlas"]
    for key in ("atlasRoot", "selectedDir", "atlasDirs", "atlasImages", "lastEdit", "expandedDirectories", "canStart"):
        assert key in atlas, ("testState missing atlas editor field", key, atlas)
    return atlas


def assert_left_aligned_grid(report, thumbnail_size=96, scale=1):
    controls = report["controls"]
    pane = controls["atlas-editor-thumbnails"]
    tiles = [rect for name, rect in controls.items()
             if name.startswith(("atlas-subdir:", "atlas-thumbnail:"))]
    assert tiles, controls
    rows = {}
    for rect in tiles:
        rows.setdefault(rect[1], []).append(rect)
        assert (thumbnail_size + 18) * scale - 2 <= rect[2] - rect[0] < (thumbnail_size + 18) * scale * 2, rect
        assert pane[0] <= rect[0] < rect[2] <= pane[2], (rect, pane)
    left = min(rect[0] for rect in tiles)
    assert 0 <= left - pane[0] <= 20 * scale, (left, pane)
    for row in rows.values():
        row.sort(key=lambda rect: rect[0])
        assert abs(row[0][0] - left) <= 1, row
        assert all(abs((rect[2] - rect[0]) - (row[0][2] - row[0][0])) <= 1 for rect in row), row
    return [rows[y] for y in sorted(rows)]


def assert_grid_image_enlarged(report, screenshot, thumbnail_size, scale):
    # Check rendered image pixels, so widening just the tile without the image fails.
    rect = next(rect for name, rect in report["controls"].items() if name.startswith("atlas-thumbnail:"))
    with Image.open(screenshot).convert("RGB") as shot:
        y = round(rect[1] + (rect[2] - rect[0] - 18 * scale) / 2)
        colored = [x for x in range(round(rect[0]), round(rect[2]))
                   if shot.getpixel((x, y)) == (80, 120, 180)]
    assert colored, rect
    actual_side = colored[-1] - colored[0] + 1
    assert actual_side > thumbnail_size * scale + 1, (actual_side, thumbnail_size, scale)
    assert abs(actual_side - (rect[2] - rect[0] - 18 * scale)) <= 2, (actual_side, rect)


def fixed_double_click(frame, rect):
    # Resolve once before clicking. Both presses and releases stay at the same
    # screen position, even if a broken first click moves the directory row.
    x, y = (rect[0] + rect[2]) / 2, (rect[1] + rect[3]) / 2
    return [{"frame": frame - 1, "op": "pointer", "x": x, "y": y}] + [
        {"frame": frame + offset, "op": "pointer", "x": x, "y": y, "down": down}
        for offset, down in [(0, True), (1, False), (3, True), (4, False)]
    ]


def navigation_regression(exe):
    target = ATLAS / "Z滚动" / "D30" / "Nested" / "NavTarget"
    target.mkdir(parents=True, exist_ok=True)
    key = "atlas-dir:Z滚动\\D30\\Nested\\NavTarget"
    for i in range(12):
        image(ATLAS / "C" / f"nav{i:02d}.png", (20, 30 + i, 90, 255))
    prefix = [{"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "C")},
              {"frame": 30, "op": "atlas-select-image", "path": str(ATLAS / "C" / "大图.png")},
              {"frame": 65, "op": "atlas-checkpoint", "label": "loaded"}]
    prefix += search_edit(70, "atlas-tree-search", "NavTarget")
    baseline = run(exe, "navigation_filtered_baseline", prefix, frames=90)
    loaded = next(e for e in baseline["events"] if e.get("label") == "loaded")["atlas"]
    assert loaded["thumbnailLoaded"] >= 6 and loaded["previewWidth"] == 1600, loaded
    dbl = fixed_double_click(95, baseline["controls"][key])

    def checkpoint(frame, label):
        return {"frame": frame, "op": "atlas-checkpoint", "label": label}

    def checkpoints(report):
        return {e["label"]: e for e in report["events"] if e["op"] == "atlas-checkpoint"}

    def located(snapshot):
        a = snapshot["atlas"]
        assert a["selectedDir"] == str(target) and a["treeSearch"] == "", a
        assert not a["pendingRevealDir"] and not a["pendingSelectedDir"], a
        assert str(target.parent) in a["expandedDirectories"], a
        row, tree = snapshot["controls"][key], snapshot["controls"]["atlas-directory-tree"]
        assert tree[1] <= row[1] and row[3] <= tree[3], (tree, row)
        assert a["textureReleaseViolations"] == 0, a

    # Check the first navigation before starting another search. Keep per-frame
    # samples in the report so failures show selection/layout/scroll ordering.
    first = prefix + dbl + [checkpoint(f, f"step{f}") for f in range(99, 106)] + [checkpoint(125, "first")]
    repeat = first + search_edit(135, "atlas-tree-search", "NavTarget") + \
        fixed_double_click(155, baseline["controls"][key]) + [checkpoint(180, "second")]
    report = run(exe, "navigation_first_and_second", repeat, frames=185)
    points = checkpoints(report)
    located(points["first"])
    located(points["second"])
    assert points["first"]["atlas"]["directoryLoads"] == points["loaded"]["atlas"]["directoryLoads"] + 1
    assert points["second"]["atlas"]["directoryLoads"] == points["first"]["atlas"]["directoryLoads"]
    assert points["first"]["atlas"]["releasedDrawnTextures"] >= 6
    assert points["first"]["atlas"]["retiredTextures"] == 0

    held = prefix + [{"frame": 91, "op": "atlas-browser-hold", "hold": True}] + dbl
    delayed = run(exe, "navigation_delayed_scan_resize", held + [checkpoint(108, "pending"),
        {"frame": 110, "op": "window-size", "name": "打包图集", "width": 1100, "height": 700},
        {"frame": 120, "op": "atlas-browser-hold", "hold": False}, checkpoint(150, "settled")], frames=155)
    assert checkpoints(delayed)["pending"]["atlas"]["pendingRevealDir"] == str(target)
    located(checkpoints(delayed)["settled"])

    cancelled = run(exe, "navigation_new_search_cancels", held + search_edit(110, "atlas-tree-search", "D2") +
        [{"frame": 130, "op": "atlas-browser-hold", "hold": False}, checkpoint(150, "cancelled")], frames=155)
    assert not checkpoints(cancelled)["cancelled"]["atlas"]["pendingRevealDir"]
    assert checkpoints(cancelled)["cancelled"]["atlas"]["treeSearch"] == "D2"

    wheel = run(exe, "navigation_wheel_cancels", held + [
        {"frame": 109, "op": "hover", "target": "atlas-directory-tree"},
        {"frame": 110, "op": "wheel", "ticks": -2}, checkpoint(115, "cancelled"),
        {"frame": 120, "op": "atlas-browser-hold", "hold": False}], frames=140)
    assert not checkpoints(wheel)["cancelled"]["atlas"]["pendingRevealDir"]

    closed = run(exe, "navigation_close_reopen", held + click(110, "atlas-close") + [
        checkpoint(116, "closed"), {"frame": 120, "op": "atlas-browser-hold", "hold": False},
        {"frame": 125, "op": "atlas-editor-open", "directory": str(ATLAS / "B")},
        checkpoint(150, "reopened")], frames=155)
    assert not checkpoints(closed)["closed"]["atlas"]["pendingRevealDir"]
    assert checkpoints(closed)["reopened"]["atlas"]["selectedDir"] == str(ATLAS / "B")

    collapsed = run(exe, "navigation_collapse_cancels", held +
        click(110, "atlas-tree-toggle:Z滚动\\D30\\Nested") + [checkpoint(116, "cancelled"),
        {"frame": 120, "op": "atlas-browser-hold", "hold": False}], frames=140)
    assert not checkpoints(collapsed)["cancelled"]["atlas"]["pendingRevealDir"]
    assert str(target.parent) not in checkpoints(collapsed)["cancelled"]["atlas"]["expandedDirectories"]

    switched = run(exe, "navigation_change_target", held + [
        {"frame": 110, "op": "atlas-select-dir", "path": str(ATLAS / "B")},
        {"frame": 120, "op": "atlas-browser-hold", "hold": False}, checkpoint(150, "switched")], frames=155)
    assert not checkpoints(switched)["switched"]["atlas"]["pendingRevealDir"]
    assert checkpoints(switched)["switched"]["atlas"]["selectedDir"] == str(ATLAS / "B")

    # Confirm a rename AFTER the thumbnail grid has emitted this frame's draw
    # commands. This exercises retirement of a texture used in the SAME frame.
    renamed_path = ATLAS / "C" / "nav-renamed.png"
    renamed = run(exe, "texture_retire_after_draw", prefix[:3] + [
        {"frame": 70, "op": "atlas-rename", "path": str(ATLAS / "C" / "nav00.png"), "confirm": False},
    ] + search_edit(76, "atlas-rename-name", renamed_path.name) + click(88, "atlas-rename-confirm") +
        [checkpoint(110, "released")], frames=115)
    a = checkpoints(renamed)["released"]["atlas"]
    assert renamed_path.is_file(), a
    assert a["retiredDrawnThisFrame"] > 0 and a["texturesReleased"] > 0, a
    assert a["textureReleaseViolations"] == 0 and a["retiredTextures"] == 0, a


def thumbnail_selection_regression(exe):
    def make_ascii_images():
        for index, name in enumerate(("a.png", "b.png", "c.png", "d.png")):
            image(ATLAS / "A" / name, (20 + index * 20, 80, 140, 255))

    fixture()
    make_ascii_images()
    a, b, c, d = [str(ATLAS / "A" / name) for name in ("a.png", "b.png", "c.png", "d.png")]
    rename_target = ATLAS / "A" / "renamed.png"
    rename_actions = [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
    ] + click(12, "atlas-thumbnail:" + a) + modified_click(16, "atlas-thumbnail:" + c, "ctrl") + \
        modified_click(22, "atlas-thumbnail:" + d, "shift") + \
        modified_click_combo(28, "atlas-thumbnail:" + a, ("ctrl", "shift")) + [
            {"frame": 35, "op": "atlas-checkpoint", "label": "selected"},
        ] + press(38, "f2") + replace_active_text(44, rename_target.stem) + \
        press(54, "enter") + [{"frame": 78, "op": "atlas-checkpoint", "label": "renamed"}]
    renamed = run(exe, "thumbnail_selection_rename", rename_actions, frames=84)
    points = {e["label"]: e for e in renamed["events"] if e["op"] == "atlas-checkpoint"}
    selected = points["selected"]["atlas"]
    assert selected["selectedImages"] == [a, b, c, d], selected
    assert selected["selectedImage"] == a and selected["selectionAnchor"] == c, selected
    after = points["renamed"]["atlas"]
    assert after["selectedImages"] == [b, c, d, str(rename_target)], after
    assert after["selectedImage"] == str(rename_target) and after["selectionAnchor"] == c, after
    assert rename_target.is_file() and not (ATLAS / "A" / "a.png").exists(), after

    fixture()
    make_ascii_images()
    a, b, c, d = [str(ATLAS / "A" / name) for name in ("a.png", "b.png", "c.png", "d.png")]
    delete_actions = [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
    ] + click(12, "atlas-thumbnail:" + a) + modified_click(16, "atlas-thumbnail:" + b, "ctrl") + \
        modified_click(22, "atlas-thumbnail:" + c, "ctrl") + press(30, "del") + \
        click(34, "atlas-delete-confirm") + [{"frame": 58, "op": "atlas-checkpoint", "label": "deleted"}]
    deleted = run(exe, "thumbnail_selection_delete", delete_actions, frames=64)
    after_delete = next(e for e in deleted["events"] if e.get("label") == "deleted")["atlas"]
    assert not (ATLAS / "A" / "a.png").exists()
    assert not (ATLAS / "A" / "b.png").exists()
    assert not (ATLAS / "A" / "c.png").exists()
    assert (ATLAS / "A" / "d.png").is_file(), after_delete
    assert after_delete["selectedImages"] == [] and after_delete["selectedImage"] == "", after_delete

    fixture()
    make_ascii_images()
    a, b = [str(ATLAS / "A" / name) for name in ("a.png", "b.png")]
    active = run(exe, "thumbnail_inline_rename_active", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
    ] + click(12, "atlas-thumbnail:" + a) + press(18, "f2") + [
        {"frame": 22, "op": "atlas-checkpoint", "label": "active"},
    ] + press(24, "escape") + [{"frame": 30, "op": "atlas-checkpoint", "label": "cancelled"}], frames=34)
    active_points = {e["label"]: e for e in active["events"] if e["op"] == "atlas-checkpoint"}
    active_atlas = active_points["active"]["atlas"]
    assert active_atlas["inlineRenameActive"] and active_atlas["inlineRenamePath"] == a, active_atlas
    assert active_atlas["inlineRenameName"] == "a" and "atlas-inline-rename" in active_points["active"]["controls"], active_atlas
    cancelled_atlas = active_points["cancelled"]["atlas"]
    assert not cancelled_atlas["inlineRenameActive"] and (ATLAS / "A" / "a.png").is_file(), cancelled_atlas

    switched = run(exe, "thumbnail_inline_rename_directory_switch", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
    ] + click(12, "atlas-thumbnail:" + a) + press(18, "f2") + click(26, "atlas-dir:B") +
        [{"frame": 42, "op": "atlas-checkpoint", "label": "switched"}], frames=46)
    switched_atlas = next(e for e in switched["events"] if e.get("label") == "switched")["atlas"]
    assert not switched_atlas["inlineRenameActive"] and switched_atlas["selectedDir"].endswith("\\B"), switched_atlas

    blurred = run(exe, "thumbnail_inline_rename_blur", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
    ] + click(12, "atlas-thumbnail:" + a) + press(18, "f2") + replace_active_text(23, "blurred") +
        click(32, "atlas-thumbnail:" + b) + [{"frame": 52, "op": "atlas-checkpoint", "label": "blurred"}], frames=56)
    blurred_atlas = next(e for e in blurred["events"] if e.get("label") == "blurred")["atlas"]
    assert (ATLAS / "A" / "blurred.png").is_file() and not (ATLAS / "A" / "a.png").exists(), blurred_atlas
    assert blurred_atlas["selectedImage"] == b and not blurred_atlas["inlineRenameActive"], blurred_atlas

    # 不改名就直接点别的缩略图同样要退出改名状态：旧实现把它当成重名报错并重新聚焦，
    # 点多少下都退不出来。
    fixture()
    make_ascii_images()
    a, b = [str(ATLAS / "A" / name) for name in ("a.png", "b.png")]
    unchanged = run(exe, "thumbnail_inline_rename_blur_unchanged", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
    ] + click(12, "atlas-thumbnail:" + a) + press(18, "f2") + click(26, "atlas-thumbnail:" + b) +
        [{"frame": 46, "op": "atlas-checkpoint", "label": "unchanged"}], frames=50)
    unchanged_atlas = next(e for e in unchanged["events"] if e.get("label") == "unchanged")["atlas"]
    assert not unchanged_atlas["inlineRenameActive"], unchanged_atlas
    assert unchanged_atlas["selectedImage"] == b, unchanged_atlas
    assert (ATLAS / "A" / "a.png").is_file() and not unchanged_atlas["error"], unchanged_atlas

    fixture()
    make_ascii_images()
    a = str(ATLAS / "A" / "a.png")
    invalid = run(exe, "thumbnail_inline_rename_invalid", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
    ] + click(12, "atlas-thumbnail:" + a) + press(18, "f2") + replace_active_text(23, "bad/name") +
        press(28, "enter") + [{"frame": 40, "op": "atlas-checkpoint", "label": "invalid"}], frames=44)
    invalid_atlas = next(e for e in invalid["events"] if e.get("label") == "invalid")["atlas"]
    assert invalid_atlas["inlineRenameActive"] and "名称无效" in invalid_atlas["error"], invalid_atlas
    assert (ATLAS / "A" / "a.png").is_file()

    fixture()
    make_ascii_images()
    a = str(ATLAS / "A" / "a.png")
    list_view = run(exe, "thumbnail_inline_rename_list", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 6, "op": "atlas-view", "grid": False},
    ] + click(12, "atlas-thumbnail:" + a) + press(18, "f2") + [
        {"frame": 22, "op": "atlas-checkpoint", "label": "list-active"},
    ] + press(24, "escape"), frames=30)
    list_atlas = next(e for e in list_view["events"] if e.get("label") == "list-active")["atlas"]
    assert list_atlas["gridView"] is False and list_atlas["inlineRenameActive"], list_atlas

    # 缩略图区像资源管理器一样同时列出子目录和图片：单击子目录只高亮、不进入，
    # 双击才进入该目录并加载它的图片。
    fixture()
    make_ascii_images()
    folder = ATLAS / "A" / "子目录"
    clicked = run(exe, "thumbnail_subdir_single_click", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 4, "op": "atlas-browser-wait"},
    ] + click(10, "atlas-subdir:" + str(folder)) + [
        {"frame": 26, "op": "atlas-checkpoint", "label": "clicked"},
    ], frames=30)
    clicked_atlas = next(e for e in clicked["events"] if e.get("label") == "clicked")["atlas"]
    assert Path(clicked_atlas["selectedSubdir"]).resolve() == folder.resolve(), clicked_atlas
    assert Path(clicked_atlas["selectedDir"]).resolve() == (ATLAS / "A").resolve(), clicked_atlas
    assert "atlas-subdir-selected" in clicked["controls"], clicked["controls"]

    opened = run(exe, "thumbnail_subdir_double_click", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 4, "op": "atlas-browser-wait"},
    ] + double_click(10, "atlas-subdir:" + str(folder)) + [
        {"frame": 44, "op": "atlas-checkpoint", "label": "opened"},
    ], frames=48)
    opened_atlas = next(e for e in opened["events"] if e.get("label") == "opened")["atlas"]
    assert Path(opened_atlas["selectedDir"]).resolve() == folder.resolve(), opened_atlas
    assert {Path(path).name for path in opened_atlas["atlasImages"]} == {"嵌套.png"}, opened_atlas


def thumbnail_navigation_regression(exe):
    # Enter a visible folder tile whose tree row is below a long open sibling.
    # Also cover filtered/collapsed trees, both resource roots and both views.
    game = OUT / "ThumbnailNavigationProject"
    project = game / "tools" / "CocosCreator" / "project"
    (project / "assets" / "Prefab").mkdir(parents=True, exist_ok=True)
    for root_name, root, key_prefix in (
        ("atlas", project / "UIAtlas2", ""), ("texture", game / "client" / "mui" / "Texture", "Texture\\"),
    ):
        parent = root / "ThumbnailNav"
        target = parent / "ZTarget"
        (target / "Child").mkdir(parents=True, exist_ok=True)
        image(target / "inside.png", (40, 120, 220, 255))
        for index in range(45):
            (parent / "ABefore" / f"D{index:02d}").mkdir(parents=True, exist_ok=True)
        parent_key = key_prefix + "ThumbnailNav"
        target_key = "atlas-dir:" + parent_key + "\\ZTarget"
        for grid in (True, False):
            for filtered in (False, True):
                actions = [
                    {"frame": 2, "op": "atlas-editor-open", "directory": str(parent)},
                    {"frame": 4, "op": "atlas-view", "grid": grid},
                ] + click(30, "atlas-dir:" + parent_key) + click(36, "atlas-tree-toggle:" + parent_key + "\\ABefore") + [
                    {"frame": 45, "op": "atlas-checkpoint", "label": "before"},
                    {"frame": 47, "op": "atlas-browser-hold", "hold": True},
                ]
                if filtered:
                    actions += click(48, "atlas-tree-toggle:" + parent_key) + [
                        {"frame": 51, "op": "atlas-tree-search", "query": "no-matching-directory"},
                    ]
                actions += double_click(56, "atlas-subdir:" + str(target)) + [
                    {"frame": 66, "op": "atlas-checkpoint", "label": "pending"},
                    {"frame": 70, "op": "atlas-browser-hold", "hold": False},
                ]
                report = run(exe, f"thumbnail_navigation_{root_name}_{grid}_{filtered}", actions, frames=90, project=project)
                points = {e["label"]: e for e in report["events"] if e["op"] == "atlas-checkpoint"}
                before = points["before"]
                assert not before["atlas"]["browserLoading"]
                assert before["controls"][target_key][1] >= before["controls"]["atlas-directory-tree"][3]
                assert points["pending"]["atlas"]["pendingRevealDir"] == str(target)
                atlas = report["atlas"]
                assert atlas["selectedDir"] == str(target) and atlas["treeSearch"] == "", atlas
                assert all(str(path) in atlas["expandedDirectories"] for path in (root, parent, target)), atlas
                assert "atlas-dir:" + parent_key + "\\ZTarget\\Child" in report["controls"]
                row, tree = report["controls"][target_key], report["controls"]["atlas-directory-tree"]
                assert tree[1] <= row[1] and row[3] <= tree[3], (tree, row)
                assert atlas["treeScrollY"] > 0 and atlas["edgeReveals"] >= 1, atlas
                assert not atlas["pendingRevealDir"] and not atlas["pendingSelectedDir"], atlas
                assert atlas["directoryLoads"] == before["atlas"]["directoryLoads"] + 1, atlas
                assert {Path(path).name for path in atlas["atlasImages"]} == {"inside.png"}
                assert atlas["textureReleaseViolations"] == 0, atlas



def thumbnail_open_directory_regression(exe):
    import uuid
    from gui_workspace_tabs import right_click

    project = OUT / ("ImageMenuProject_" + uuid.uuid4().hex[:8]) / "tools/CocosCreator/project"
    (project / "assets/Prefab").mkdir(parents=True)
    directory = project / "UIAtlas2/中文 目录"
    paths = [directory / name for name in ("a 已选.png", "b 多选.png", "c 右键目标.png")]
    for index, path in enumerate(paths):
        image(path, (40 + index * 50, 80, 150, 255))

    for grid in (True, False):
        opening = [
            {"frame": 2, "op": "atlas-editor-open", "directory": str(directory)},
            {"frame": 4, "op": "atlas-browser-wait"},
            {"frame": 6, "op": "atlas-view", "grid": grid},
        ]
        for selection in ("none", "other", "multi"):
            actions = list(opening)
            selected = []
            if selection != "none":
                actions += click(12, "atlas-thumbnail:" + str(paths[0]))
                selected.append(str(paths[0]))
            if selection == "multi":
                actions += modified_click(18, "atlas-thumbnail:" + str(paths[1]), "ctrl")
                selected.append(str(paths[1]))
            report = run(exe, f"thumbnail_open_directory_{grid}_{selection}", actions +
                         right_click(26, "atlas-thumbnail:" + str(paths[2])) +
                         click(32, "atlas-image-open-directory-menu"), frames=38, project=project)
            atlas = report["atlas"]
            assert Path(atlas["lastExplorerPath"]).resolve() == paths[2].resolve(), atlas
            assert atlas["lastExplorerSelect"], atlas
            assert atlas["selectedImages"] == selected and atlas["open"], atlas
            assert all(path.is_file() for path in paths)

        # The existing header action still follows the selected image.
        header = run(exe, f"thumbnail_header_open_directory_{grid}", opening +
                     click(12, "atlas-thumbnail:" + str(paths[0])) +
                     click(18, "atlas-open-active-path"), frames=24, project=project)
        assert Path(header["atlas"]["lastExplorerPath"]).resolve() == paths[0].resolve()


def folder_thumbnail_menu_regression(exe):
    import uuid
    from gui_workspace_tabs import right_click
    from gui_texture_meta import assert_folder_meta

    game = OUT / ("FolderMenuProject_" + uuid.uuid4().hex[:8])
    project = game / "tools/CocosCreator/project"
    (project / "assets/Prefab").mkdir(parents=True)
    (project / "UIAtlas2").mkdir()

    def checkpoint(frame, label):
        return {"frame": frame, "op": "atlas-checkpoint", "label": label}

    def point(report, label):
        return next(e for e in report["events"] if e.get("label") == label)

    def prepare(name, texture, grid):
        root = game / "client/mui/Texture" if texture else project / "UIAtlas2"
        parent = root / name
        folder = parent / "Folder.v1"
        folder.mkdir(parents=True)
        (parent / "Other").mkdir()
        image(folder / "inside.png", (40, 100, 180, 255))
        image(parent / "image.png", (180, 40, 100, 255))
        meta = Path(str(folder) + ".meta")
        if texture:
            meta.write_text(json.dumps(dict(ver="1.1.3", uuid=str(uuid.uuid4()), importer="folder",
                                           isBundle=False, subMetas={})), encoding="utf-8")
        opening = [
            {"frame": 2, "op": "atlas-editor-open", "directory": str(parent)},
            {"frame": 4, "op": "atlas-browser-wait"},
            {"frame": 6, "op": "atlas-view", "grid": grid},
        ]
        return parent, folder, opening

    for texture in (False, True):
        for grid in (True, False):
            suffix = f"{texture}_{grid}"
            scale = 1.5 if texture else 1
            parent, folder, opening = prepare("Reveal 中文 " + suffix, texture, grid)
            revealed = run(exe, "folder_menu_open_directory_" + suffix, opening +
                           click(10, "atlas-thumbnail:" + str(parent / "image.png")) +
                           right_click(16, "atlas-subdir:" + str(folder)) +
                           click(24, "atlas-subdir-open-directory-menu"), frames=32, project=project)
            atlas = revealed["atlas"]
            assert Path(atlas["lastExplorerPath"]).resolve() == folder.resolve(), atlas
            assert atlas["lastExplorerSelect"] and atlas["open"], atlas
            assert atlas["selectedDir"] == str(parent) and atlas["selectedSubdir"] == str(folder), atlas
            assert not atlas["selectedImages"] and (folder / "inside.png").is_file(), atlas

            tree_target = "atlas-dir:" + ("Texture\\" if texture else "") + parent.name
            tree = run(exe, "folder_tree_open_directory_" + suffix, opening +
                       right_click(12, tree_target) +
                       click(20, "atlas-dir-open-directory-menu"), frames=28, project=project)
            assert Path(tree["atlas"]["lastExplorerPath"]).resolve() == parent.resolve()
            assert tree["atlas"]["lastExplorerSelect"] and tree["atlas"]["open"]

            header = run(exe, "folder_header_open_directory_" + suffix, opening +
                         click(12, "atlas-open-active-path"), frames=20, project=project)
            assert Path(header["atlas"]["lastExplorerPath"]).resolve() == parent.resolve()
            assert not header["atlas"]["lastExplorerSelect"]

            parent, folder, opening = prepare("Rename" + suffix, texture, grid)
            old_meta = assert_folder_meta(folder) if texture else None
            target = parent / "新名.v2"
            actions = opening + click(10, "atlas-thumbnail:" + str(parent / "image.png")) + \
                right_click(16, "atlas-subdir:" + str(folder)) + [checkpoint(20, "menu")] + \
                click(24, "atlas-subdir-rename-menu") + [checkpoint(28, "editing")] + \
                replace_active_text(32, target.name) + press(38, "enter") + \
                [{"frame": 46, "op": "atlas-browser-wait"}]
            report = run(exe, "folder_menu_rename_" + suffix, actions, frames=54,
                         extra=("--ui-scale", str(scale)), project=project)
            menu = point(report, "menu")
            assert {"atlas-subdir-delete-menu", "atlas-subdir-rename-menu"} <= menu["controls"].keys()
            assert menu["atlas"]["selectedSubdir"] == str(folder)
            assert menu["atlas"]["selectedDir"] == str(parent) and not menu["atlas"]["selectedImages"]
            editing = point(report, "editing")
            assert editing["atlas"]["inlineRenameDirectory"] and editing["atlas"]["inlineRenameName"] == folder.name
            field, tile = editing["controls"]["atlas-inline-rename"], editing["controls"]["atlas-subdir:" + str(folder)]
            assert tile[0] <= field[0] < field[2] <= tile[2] and tile[1] <= field[1] < field[3] <= tile[3]
            assert target.is_dir() and (target / "inside.png").is_file() and not folder.exists()
            assert report["atlas"]["selectedDir"] == str(parent) and report["atlas"]["selectedSubdir"] == str(target)
            assert str(target) in report["atlas"]["atlasSubdirs"] and str(target) in report["atlas"]["atlasDirs"]
            assert not report["atlas"]["inlineRenameActive"]
            if texture:
                assert assert_folder_meta(target)["uuid"] == old_meta["uuid"]
                assert not Path(str(folder) + ".meta").exists()

            parent, folder, opening = prepare("Delete" + suffix, texture, grid)
            cancelling = opening + right_click(12, "atlas-subdir:" + str(folder)) + \
                click(18, "atlas-subdir-delete-menu") + click(24, "atlas-delete-cancel")
            cancelled = run(exe, "folder_delete_cancel_" + suffix, cancelling, frames=32, project=project)
            assert (folder / "inside.png").exists() and cancelled["atlas"]["selectedSubdir"] == str(folder)
            actions = opening + click(12, "atlas-subdir:" + str(folder)) + press(18, "del") if grid else \
                opening + right_click(12, "atlas-subdir:" + str(folder)) + click(18, "atlas-subdir-delete-menu")
            deleted = run(exe, "folder_delete_confirm_" + suffix, actions + click(24, "atlas-delete-confirm") +
                          [{"frame": 32, "op": "atlas-browser-wait"}], frames=42, project=project)
            assert not folder.exists() and (parent / "Other").exists() and (parent / "image.png").is_file()
            assert deleted["atlas"]["selectedDir"] == str(parent) and not deleted["atlas"]["selectedSubdir"]
            assert str(folder) not in deleted["atlas"]["atlasSubdirs"] and str(folder) not in deleted["atlas"]["atlasDirs"]
            if texture:
                assert not Path(str(folder) + ".meta").exists()

    for grid in (True, False):
        for mode, new_name in (("escape", "Cancelled"), ("unchanged", "Folder.v1"),
                               ("case", "folder.v1"), ("invalid", "bad/name"), ("duplicate", "Other"),
                               ("blur_folder", "Renamed.v3"), ("blur_image", "Renamed.v3")):
            parent, folder, opening = prepare(f"Edge_{grid}_{mode}", False, grid)
            actions = opening + click(12, "atlas-subdir:" + str(folder)) + press(18, "f2") + \
                replace_active_text(24, new_name)
            if mode == "escape":
                actions += press(32, "escape")
            elif mode.startswith("blur"):
                selected = "atlas-subdir:" + str(parent / "Other") if mode == "blur_folder" else "atlas-thumbnail:" + str(parent / "image.png")
                actions += click(34, selected)
            else:
                actions += press(32, "enter")
                if mode in ("invalid", "duplicate"):
                    actions += [checkpoint(38, "rejected")] + click(44, "atlas-subdir:" + str(parent / "Other"))
            actions += [{"frame": 52, "op": "atlas-browser-wait"}]
            report = run(exe, f"folder_rename_{grid}_{mode}", actions, frames=60, project=project)
            assert not report["atlas"]["inlineRenameActive"], report["atlas"]
            if mode.startswith("blur"):
                assert not folder.exists() and (parent / new_name / "inside.png").is_file()
                if mode == "blur_folder":
                    assert report["atlas"]["selectedSubdir"] == str(parent / "Other")
                else:
                    assert report["atlas"]["selectedImage"] == str(parent / "image.png")
            else:
                assert folder.is_dir()
            if mode in ("invalid", "duplicate"):
                rejected = point(report, "rejected")["atlas"]
                assert rejected["inlineRenameActive"] and rejected["error"]
                assert report["atlas"]["error"] and report["atlas"]["selectedSubdir"] == str(parent / "Other")

    for mode in ("switch", "close", "disappear", "refresh"):
        parent, folder, opening = prepare("Lifecycle_" + mode, False, True)
        actions = opening + click(12, "atlas-subdir:" + str(folder)) + press(18, "f2")
        if mode == "switch":
            actions += [{"frame": 26, "op": "atlas-select-dir", "path": str(parent / "Other")}]
        elif mode == "close":
            actions += click(26, "atlas-close")
        elif mode == "disappear":
            actions += [{"frame": 26, "op": "atlas-delete", "path": str(folder), "confirm": True},
                        {"frame": 30, "op": "atlas-browser-wait"}]
        else:
            actions += [{"frame": 26, "op": "atlas-refresh-editor"}, {"frame": 30, "op": "atlas-browser-wait"}]
        report = run(exe, "folder_rename_" + mode, actions, frames=40, project=project)
        assert report["atlas"]["inlineRenameActive"] == (mode == "refresh"), report["atlas"]
    print("PASS folder thumbnail menus, rename, recycle, metadata and lifecycle", flush=True)


def thumbnail_layout_stability_regression(exe):
    project = OUT / "ThumbnailLayoutProject" / "tools" / "CocosCreator" / "project"
    (project / "assets" / "Prefab").mkdir(parents=True, exist_ok=True)
    folders = {}
    for count in (0, 1, 17, 48):
        folder = project / "UIAtlas2" / f"Images{count}"
        folder.mkdir(parents=True, exist_ok=True)
        for index in range(count):
            image(folder / f"image{index:02d}.png", (80, 120, 180, 255))
        folders[count] = folder

    # At 150% scale, seventeen tiles straddle the scrollbar threshold at these
    # dialog heights. Automatic scrollbars used to alternate tile widths every frame.
    cases = [
        ("critical_1380", 17, True, 96, 1980, 1380),
        ("critical_1388", 17, True, 96, 1980, 1388),
        ("empty", 0, True, 96, 1980, 1380),
        ("single", 1, True, 96, 1980, 1380),
        ("overflow", 48, True, 96, 1980, 1380),
        ("list", 48, False, 96, 1980, 1380),
        ("larger_tiles", 17, True, 128, 1980, 1380),
        ("resized", 17, True, 96, 1600, 1100),
    ]
    actions = [
        {"frame": 1, "op": "viewport-size", "width": 3840, "height": 2054},
        {"frame": 2, "op": "atlas-editor-open", "directory": str(folders[17])},
        {"frame": 3, "op": "atlas-browser-wait"},
    ]
    for index, (label, count, grid, size, width, height) in enumerate(cases):
        start = 10 + index * 96
        actions += [
            {"frame": start, "op": "atlas-select-dir", "path": str(folders[count])},
            {"frame": start, "op": "atlas-view", "grid": grid, "thumbnailSize": size},
            {"frame": start, "op": "window-size", "name": "打包图集", "width": width, "height": height},
            {"frame": start + 1, "op": "atlas-browser-wait"},
        ]
        actions += [{"frame": frame, "op": "atlas-checkpoint", "label": label}
                    for frame in range(start + 30, start + 90)]
    report = run(exe, "thumbnail_layout_stability", actions, frames=start + 92,
                 extra=("--ui-scale", "1.5"), project=project)
    toolbar = ("atlas-view-grid", "atlas-view-list", "atlas-thumbnail-minus",
               "atlas-thumbnail-size", "atlas-thumbnail-plus", "atlas-add-files")
    for label, count, grid, size, width, height in cases:
        samples = [event for event in report["events"]
                   if event["op"] == "atlas-checkpoint" and event["label"] == label]
        assert len(samples) == 60, (label, len(samples))
        assert all(b["frame"] == a["frame"] + 1 for a, b in zip(samples, samples[1:])), label
        baseline = None
        for sample in samples:
            atlas, controls = sample["atlas"], sample["controls"]
            assert not atlas["browserLoading"] and len(atlas["atlasImages"]) == count, (label, atlas)
            assert atlas["gridView"] == grid and atlas["thumbnailSize"] == size, (label, atlas)
            bounds = atlas["dialogBounds"]
            assert bounds[2] - bounds[0] == width and bounds[3] - bounds[1] == height, (label, bounds)
            tiles = {name: rect for name, rect in controls.items() if name.startswith("atlas-thumbnail:")}
            assert len(tiles) == count, (label, tiles)
            first_y = min((rect[1] for rect in tiles.values()), default=0)
            columns = sum(rect[1] == first_y for rect in tiles.values())
            layout = {"tiles": tiles, "columns": columns,
                      "pane": controls["atlas-editor-thumbnails"],
                      "toolbar": {name: controls[name] for name in toolbar}}
            if baseline is None:
                baseline = layout
            assert layout == baseline, (label, sample["frame"], "thumbnail layout changed between frames")
        if label == "overflow":
            assert max(rect[3] for rect in baseline["tiles"].values()) > baseline["pane"][3], baseline
        print("PASS thumbnail layout stable for 60 consecutive frames:", label, flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    parser.add_argument("--folder-menu-only", action="store_true")
    parser.add_argument("--thumbnail-layout-only", action="store_true")
    parser.add_argument("--thumbnail-open-directory-only", action="store_true")
    args = parser.parse_args()
    exe = args.exe.resolve()
    if args.thumbnail_open_directory_only:
        thumbnail_open_directory_regression(exe)
        return
    if args.thumbnail_layout_only:
        thumbnail_layout_stability_regression(exe)
        return
    if args.folder_menu_only:
        folder_thumbnail_menu_regression(exe)
        return
    fixture()
    actions = [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 4, "op": "atlas-select-dir", "path": str(ATLAS / "A")},
        {"frame": 6, "op": "atlas-add-files", "paths": [str(EXTERNAL / "单张.png")]},
        {"frame": 8, "op": "atlas-add-directory", "paths": [str(EXTERNAL / "导入目录")]},
        {"frame": 12, "op": "atlas-select-dir", "path": str(ATLAS / "A" / "子目录")},
        {"frame": 14, "op": "atlas-add-files", "paths": [str(EXTERNAL / "单张.png")]},
        {"frame": 16, "op": "atlas-refresh-editor"},
        {"frame": 18, "op": "atlas-select-dir", "path": str(ATLAS / "A")},
        {"frame": 20, "op": "atlas-rename", "path": str(ATLAS / "A" / "单张.png"),
         "name": "重命名.png", "confirm": True},
        {"frame": 22, "op": "atlas-delete", "path": str(ATLAS / "A" / "甲.png"), "confirm": True},
        {"frame": 24, "op": "atlas-select-dir", "path": str(ATLAS / "B")},
        {"frame": 26, "op": "drop-files", "target": "atlas-editor-thumbnails",
         "paths": [str(EXTERNAL / "拖放.png")]},
        {"frame": 30, "op": "atlas-refresh-editor"},
        {"frame": 32, "op": "atlas-tree-search", "query": "A"},
        {"frame": 34, "op": "atlas-tree-search", "query": "A"},
        {"frame": 36, "op": "atlas-tree-clear"},
        {"frame": 38, "op": "atlas-select-image", "path": str(ATLAS / "B" / "乙.png")},
        {"frame": 40, "op": "atlas-view", "grid": False, "thumbnailSize": 120, "previewMode": 2},
    ]
    report = run(exe, "editor_operations", actions, frames=48)
    editor = state(report)
    assert Path(editor["atlasRoot"]).resolve() == ATLAS.resolve()
    assert Path(editor["selectedDir"]).resolve() == (ATLAS / "B").resolve()
    assert {Path(path).resolve() for path in editor["atlasDirs"]} >= {
        (ATLAS / "A").resolve(), (ATLAS / "A" / "子目录").resolve(), (ATLAS / "B").resolve()
    }
    # The host may accept or reject synthetic WM_DROPFILES before the modal sees it.
    # Validate both outcomes against the files that were actually imported.
    expected_images = {"乙.png"}
    dropped = ATLAS / "B" / "拖放.png"
    if dropped.exists():
        assert dropped.read_bytes() == (EXTERNAL / "拖放.png").read_bytes()
        expected_images.add(dropped.name)
    assert {Path(path).name for path in editor["atlasImages"]} == expected_images
    assert editor["selectedImage"].endswith("B\\乙.png")
    assert not editor["gridView"] and editor["thumbnailSize"] == 120 and editor["previewMode"] == 2
    for control in ("atlas-tree-search", "atlas-tree-clear", "atlas-view-grid", "atlas-view-list", "atlas-thumbnail-size", "atlas-preview"):
        assert control in report["controls"], control
    assert "atlas-add-directory" not in report["controls"]
    assert "atlas-preview-zoom-active:2" in report["controls"]
    assert "atlas-refresh-editor" not in report["controls"]
    tree = report["controls"]["atlas-directory-tree"]
    close = report["controls"]["atlas-close"]
    assert close[1] > tree[3], (tree, close)
    assert (ATLAS / "A" / "重命名.png").is_file()
    assert not (ATLAS / "A" / "单张.png").exists()
    assert not (ATLAS / "A" / "甲.png").exists()
    # Directory import is deliberately flattened into the selected atlas directory.
    assert (ATLAS / "A" / "乙.png").is_file()
    assert (ATLAS / "A" / "子目录" / "乙.png").is_file() is False
    assert (ATLAS / "A" / "子目录" / "单张.png").is_file()

    # Sparse grids keep the same column widths as full rows, including folder tiles.
    fixture()
    grid_dir = ATLAS / "GridLayout"
    (grid_dir / "Folder").mkdir(parents=True, exist_ok=True)
    for index in range(3):
        image(grid_dir / f"image{index}.png", (80, 120, 180, 255))
    grid = run(exe, "thumbnail_grid_left", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(grid_dir)},
        {"frame": 6, "op": "atlas-view", "grid": True, "thumbnailSize": 96},
    ], frames=12, extra=("--ui-scale", "1"))
    thumbnails = grid["controls"]["atlas-editor-thumbnails"]
    rows = assert_left_aligned_grid(grid)
    assert len(rows) == 1 and len(rows[0]) == 4, rows
    assert thumbnails[2] - rows[0][-1][2] > 20, (rows, thumbnails)
    single = run(exe, "thumbnail_grid_single", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "B")},
    ], frames=12, extra=("--ui-scale", "1"))
    single_rows = assert_left_aligned_grid(single)
    assert len(single_rows[0]) == 1
    sparse_width = rows[0][0][2] - rows[0][0][0]
    assert abs(single_rows[0][0][2] - single_rows[0][0][0] - sparse_width) <= 1

    # Resize and zoom with enough entries to wrap; the final row starts at the same left edge.
    for index in range(6):
        image(grid_dir / f"grid{index}.png", (80, 120, 180, 255))
    for name, width, size, scale in [("narrow", 980, 96, 1), ("large", 1600, 128, 1.5)]:
        wrapped = run(exe, "thumbnail_grid_" + name, [
            {"frame": 2, "op": "atlas-editor-open", "directory": str(grid_dir)},
            {"frame": 6, "op": "atlas-view", "grid": True, "thumbnailSize": size},
            {"frame": 10, "op": "window-size", "name": "打包图集", "width": width, "height": 900},
        ], frames=16, extra=("--ui-scale", str(scale)))
        rows = assert_left_aligned_grid(wrapped, size, scale)
        assert len(rows) > 1 and len(rows[-1]) < len(rows[0]), rows
        pane = wrapped["controls"]["atlas-editor-thumbnails"]
        # Only normal padding and the vertical scrollbar remain beside a full row.
        assert 0 <= pane[2] - rows[0][-1][2] <= 32 * scale, (rows[0], pane)
        assert_grid_image_enlarged(wrapped, OUT / ("thumbnail_grid_" + name + ".png"), size, scale)

    # Selection and preview stay synchronized with adaptive tiles.
    fixture()
    selected = run(exe, "thumbnail_grid_selected", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 4, "op": "atlas-add-files", "paths": [str(EXTERNAL / "单张.png"), str(EXTERNAL / "拖放.png")]},
        {"frame": 6, "op": "atlas-view", "grid": True, "thumbnailSize": 96},
        {"frame": 8, "op": "atlas-select-image", "path": str(ATLAS / "A" / "拖放.png")},
    ], frames=14)
    assert selected["atlas"]["selectedImage"].endswith("拖放.png")
    assert "atlas-thumbnail-selected" in selected["controls"]

    # The preview chooses 1x for an image that fits and adapts oversized images.
    fixture()
    small_preview = run(exe, "preview_zoom_small", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "B")},
        {"frame": 4, "op": "atlas-select-image", "path": str(ATLAS / "B" / "乙.png")},
    ], frames=16)
    assert small_preview["atlas"]["previewMode"] == 1, small_preview["atlas"]
    assert small_preview["atlas"]["previewModeAutomatic"] is True
    assert "atlas-preview-zoom-active:1" in small_preview["controls"]

    large_preview = run(exe, "preview_zoom_large", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "C")},
        {"frame": 4, "op": "atlas-select-image", "path": str(ATLAS / "C" / "大图.png")},
    ], frames=16)
    assert large_preview["atlas"]["previewMode"] == 0, large_preview["atlas"]
    assert large_preview["atlas"]["previewModeAutomatic"] is True
    assert "atlas-preview-zoom-active:0" in large_preview["controls"]

    # A manual zoom remains selected when the preview dialog is resized.
    manual_preview = run(exe, "preview_zoom_manual", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "C")},
        {"frame": 4, "op": "atlas-select-image", "path": str(ATLAS / "C" / "大图.png")},
        {"frame": 8, "op": "atlas-view", "previewMode": 2},
        {"frame": 10, "op": "window-size", "name": "打包图集", "width": 1600, "height": 900},
    ], frames=18)
    assert manual_preview["atlas"]["previewMode"] == 2, manual_preview["atlas"]
    assert manual_preview["atlas"]["previewModeAutomatic"] is False
    assert "atlas-preview-zoom-active:2" in manual_preview["controls"]

    # 打开嵌套目录时自动展开父目录；箭头只影响展开状态，不改变当前目录。
    fixture()
    nested = run(exe, "nested_directory_location", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A" / "子目录")},
    ], frames=10)
    nested_atlas = state(nested)
    assert str(ATLAS / "A" / "子目录") == nested_atlas["selectedDir"]
    assert str(ATLAS) in nested_atlas["expandedDirectories"]
    assert str(ATLAS / "A") in nested_atlas["expandedDirectories"]
    assert "atlas-dir:A" in nested["controls"]
    assert "atlas-dir:A\\子目录" in nested["controls"]

    collapsed = run(exe, "nested_directory_collapse", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A" / "子目录")},
    ] + click(4, "atlas-tree-toggle:A"), frames=10)
    assert "atlas-dir:A" in collapsed["controls"]
    assert "atlas-dir:A\\子目录" not in collapsed["controls"]

    # Clicking a directory row selects it and opens its children; the arrow still owns collapsing.
    expanded = run(exe, "directory_click_expands", [
        {"frame": 2, "op": "atlas-editor-open"},
    ] + click(4, "atlas-dir:A"), frames=10)
    assert str(ATLAS / "A") in expanded["atlas"]["expandedDirectories"]
    assert "atlas-dir:A\\子目录" in expanded["controls"]
    # Every level is indented relative to its parent, including the first level under the root.
    assert expanded["controls"]["atlas-dir:A"][0] > expanded["controls"]["atlas-dir:."][0]
    assert expanded["controls"]["atlas-dir:A\\子目录"][0] > expanded["controls"]["atlas-dir:A"][0]

    # Switching atlases must not discard the populated tree before the scan returns.
    kept = run(exe, "directory_switch_keeps_tree", [
        {"frame": 2, "op": "atlas-editor-open"},
    ] + click(4, "atlas-dir:A") + [
        {"frame": 8, "op": "atlas-browser-hold", "hold": True},
    ] + click(10, "atlas-dir:B"), frames=16)
    assert "atlas-dir:A\子目录" in kept["controls"]
    assert kept["atlas"]["treeResets"] == 0, kept["atlas"]
    assert Path(kept["atlas"]["selectedDir"]).resolve() == (ATLAS / "B").resolve()


    # 右键目录行必须弹出菜单，且不能顺带把打包弹窗关掉。
    menu_base = run(exe, "directory_context_menu_base", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A" / "子目录")},
    ], frames=10)
    menu_row = menu_base["controls"]["atlas-dir:A\\子目录"]
    menu_x = (menu_row[0] + menu_row[2]) / 2
    menu_y = (menu_row[1] + menu_row[3]) / 2
    menu = run(exe, "directory_context_menu", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A" / "子目录")},
    ], frames=20, extra=[
        "--rclick", f"rclick:{menu_x:.0f},{menu_y:.0f};hover:5,5;hover:6,6",
    ])
    assert menu["atlas"]["open"] is True, menu["atlas"]
    assert menu["atlas"]["dirMenuOpenFrames"] >= 2, menu["atlas"]
    assert "atlas-new-directory" in menu["controls"], menu["controls"]

    # 右键别的目录行时，该行同时成为当前目录（与左键一致），中间列表随之切换，
    # 菜单目标与当前目录不会分叉。
    select_row = menu_base["controls"]["atlas-dir:B"]
    select_x = (select_row[0] + select_row[2]) / 2
    select_y = (select_row[1] + select_row[3]) / 2
    select_menu = run(exe, "directory_context_menu_selects_row", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A" / "子目录")},
    ], frames=20, extra=[
        "--rclick", f"rclick:{select_x:.0f},{select_y:.0f};hover:5,5;hover:6,6",
    ])
    assert Path(select_menu["atlas"]["selectedDir"]).resolve() == (ATLAS / "B").resolve(), select_menu["atlas"]
    assert {Path(path).name for path in select_menu["atlas"]["atlasImages"]} == {"乙.png"}, select_menu["atlas"]
    assert select_menu["atlas"]["dirMenuOpenFrames"] >= 2, select_menu["atlas"]
    assert "atlas-new-directory" in select_menu["controls"], select_menu["controls"]

    # Repeated right-clicks on different rows must keep the modal alive while
    # the shared directory menu is reopened at the latest row.
    repeat_targets = ["atlas-dir:A", "atlas-dir:B", "atlas-dir:C", "atlas-dir:.", "atlas-dir:A"]
    repeat_points = []
    for target in repeat_targets:
        row = menu_base["controls"][target]
        repeat_points.append(f"{(row[0] + row[2]) / 2:.0f},{(row[1] + row[3]) / 2:.0f}")
    repeated = run(exe, "directory_context_menu_repeated", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A" / "子目录")},
    ], frames=24, extra=["--rclick", ";".join(repeat_points)])
    assert repeated["atlas"]["open"] is True, repeated["atlas"]
    assert repeated["atlas"]["dirMenuOpenFrames"] >= 2, repeated["atlas"]
    assert "atlas-new-directory" in repeated["controls"], repeated["controls"]

    # Expanding a real nested branch before right-clicking its directory must
    # keep the modal alive. This mirrors Bag/ChildTabIcon in the game project,
    # including the nested Normal/Selected children.
    nested_menu_base = run(exe, "directory_context_menu_nested_base", [
        {"frame": 2, "op": "atlas-editor-open"},
    ] + click(4, "atlas-tree-toggle:Bag"), frames=10)
    nested_row = nested_menu_base["controls"]["atlas-dir:Bag\\ChildTabIcon"]
    nested_x = (nested_row[0] + nested_row[2]) / 2
    nested_y = (nested_row[1] + nested_row[3]) / 2
    nested_menu = run(exe, "directory_context_menu_nested", [
        {"frame": 2, "op": "atlas-editor-open"},
    ] + click(4, "atlas-tree-toggle:Bag"), frames=20, extra=[
        "--rclick", f"rclick:{nested_x:.0f},{nested_y:.0f};hover:5,5;hover:6,6",
    ])
    assert nested_menu["atlas"]["open"] is True, nested_menu["atlas"]
    assert nested_menu["atlas"]["dirMenuOpenFrames"] >= 2, nested_menu["atlas"]
    assert "atlas-new-directory" in nested_menu["controls"], nested_menu["controls"]

    # 主画布的标尺矩形留在弹窗背后，屏幕坐标会与目录树重叠。在弹窗内、恰好落在
    # 标尺竖条上的位置右键时，画布标尺菜单不能把整个模态弹窗从 ImGui 弹窗堆栈里裁掉。
    ruler = nested_menu_base["controls"]["guide-left-ruler"]
    ruler_x = (ruler[0] + ruler[2]) / 2
    assert nested_row[0] <= ruler_x <= nested_row[2], (nested_row, ruler)
    over_ruler = run(exe, "directory_context_menu_over_canvas_ruler", [
        {"frame": 2, "op": "atlas-editor-open"},
    ] + click(4, "atlas-tree-toggle:Bag"), frames=20, extra=[
        "--rclick", f"rclick:{ruler_x:.0f},{nested_y:.0f};hover:5,5;hover:6,6",
    ])
    assert over_ruler["atlas"]["open"] is True, over_ruler["atlas"]
    assert over_ruler["atlas"]["dirMenuOpenFrames"] >= 2, over_ruler["atlas"]
    assert "atlas-new-directory" in over_ruler["controls"], over_ruler["controls"]

    # 目录树排序按路径分量：展开某个目录后，子目录必须紧跟其后，而不是排到名字以它
    # 开头的兄弟目录（例如 Activity 的子目录不能排到 ActivityCalendar 之后）。
    import shutil as _order_shutil
    fixture()
    activity_dir = ATLAS / "Activity"
    (activity_dir / "ActivityItem").mkdir(parents=True, exist_ok=True)
    (ATLAS / "ActivityCalendar").mkdir(parents=True, exist_ok=True)
    order = run(exe, "directory_children_follow_parent", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(activity_dir)},
    ] + click(8, "atlas-tree-toggle:Activity") + [
        {"frame": 16, "op": "atlas-checkpoint", "label": "expanded"},
    ], frames=20)
    parent_row = order["controls"]["atlas-dir:Activity"]
    child_row = order["controls"]["atlas-dir:Activity\\ActivityItem"]
    sibling_row = order["controls"]["atlas-dir:ActivityCalendar"]
    assert parent_row[1] < child_row[1] < sibling_row[1], (parent_row, child_row, sibling_row)
    assert child_row[0] > parent_row[0], (parent_row, child_row)
    _order_shutil.rmtree(activity_dir, ignore_errors=True)
    _order_shutil.rmtree(ATLAS / "ActivityCalendar", ignore_errors=True)
    fixture()

    # 目录树改名：右键菜单「改名 / F2」进入就地编辑（和资源管理器一致），
    # 回车提交、点别的目录失焦提交。
    import shutil as _shutil
    def at_checkpoint(report, label):
        return next(e for e in report["events"] if e.get("label") == label)["atlas"]

    def clear_rename_leftovers():
        for leftover in ("A2", "A3", "A4"):
            path = ATLAS / leftover
            if path.exists():
                _shutil.rmtree(path, ignore_errors=True)

    fixture()
    clear_rename_leftovers()
    f2_rename = run(exe, "directory_inline_rename_f2", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 10, "op": "hover", "target": "atlas-directory-tree"},
    ] + press(14, "f2") + [
        {"frame": 18, "op": "atlas-checkpoint", "label": "active"},
    ] + replace_active_text(22, "A2") + press(30, "enter") + [
        {"frame": 46, "op": "atlas-checkpoint", "label": "renamed"},
    ], frames=50)
    f2_event = next(e for e in f2_rename["events"] if e.get("label") == "active")
    f2_active = f2_event["atlas"]
    assert f2_active["dirRenameActive"] and f2_active["dirRenamePath"].endswith("\\A"), f2_active
    assert f2_active["dirRenameName"] == "A" and "atlas-dir-rename" in f2_event["controls"], f2_event["controls"]
    f2_done = at_checkpoint(f2_rename, "renamed")
    assert not f2_done["dirRenameActive"], f2_done
    assert Path(f2_done["selectedDir"]).resolve() == (ATLAS / "A2").resolve(), f2_done
    assert (ATLAS / "A2").is_dir() and not (ATLAS / "A").exists(), f2_done

    fixture()
    clear_rename_leftovers()
    blur_rename = run(exe, "directory_inline_rename_blur", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 10, "op": "hover", "target": "atlas-directory-tree"},
    ] + press(14, "f2") + replace_active_text(22, "A3") + click(30, "atlas-dir:B") + [
        {"frame": 50, "op": "atlas-checkpoint", "label": "blurred"},
    ], frames=54)
    blur_done = at_checkpoint(blur_rename, "blurred")
    assert not blur_done["dirRenameActive"] and (ATLAS / "A3").is_dir(), blur_done
    assert Path(blur_done["selectedDir"]).resolve() == (ATLAS / "B").resolve(), blur_done

    fixture()
    clear_rename_leftovers()
    menu_base = run(exe, "directory_inline_rename_menu_base", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
    ], frames=10)
    rename_row = menu_base["controls"]["atlas-dir:A"]
    rename_x = (rename_row[0] + rename_row[2]) / 2
    rename_y = (rename_row[1] + rename_row[3]) / 2
    menu_rename = run(exe, "directory_inline_rename_menu", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 8, "op": "pointer", "x": rename_x, "y": rename_y},
        {"frame": 9, "op": "pointer", "x": rename_x, "y": rename_y, "down": True, "button": 1},
        {"frame": 10, "op": "pointer", "x": rename_x, "y": rename_y, "down": False, "button": 1},
        {"frame": 14, "op": "atlas-checkpoint", "label": "menu"},
    ] + click(20, "atlas-dir-rename-menu") + [
        {"frame": 28, "op": "atlas-checkpoint", "label": "active"},
    ] + replace_active_text(32, "A4") + press(40, "enter") + [
        {"frame": 56, "op": "atlas-checkpoint", "label": "renamed"},
    ], frames=60)
    menu_event = next(e for e in menu_rename["events"] if e.get("label") == "menu")
    assert "atlas-dir-rename-menu" in menu_event["controls"], menu_event["controls"]
    menu_event = next(e for e in menu_rename["events"] if e.get("label") == "active")
    menu_active = menu_event["atlas"]
    assert menu_active["dirRenameActive"] and menu_active["dirRenamePath"].endswith("\\A"), menu_active
    assert "atlas-dir-rename" in menu_event["controls"], menu_event["controls"]
    menu_done = at_checkpoint(menu_rename, "renamed")
    assert not menu_done["dirRenameActive"] and (ATLAS / "A4").is_dir(), menu_done

    clear_rename_leftovers()
    fixture()

    # 新建图集名称必须由用户输入，且严格只允许 ASCII 英文字母和数字。
    fixture()
    empty_name = run(exe, "new_directory_empty_name", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 4, "op": "atlas-new-directory", "path": str(ATLAS / "A"), "name": ""},
    ], frames=10)
    assert "英文字母或数字" in empty_name["atlas"]["error"]
    assert not (ATLAS / "A" / "新图集").exists()

    fixture()
    invalid_name = run(exe, "new_directory_invalid_name", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 4, "op": "atlas-new-directory", "path": str(ATLAS / "A"), "name": "中文_Atlas"},
    ], frames=10)
    assert "英文字母或数字" in invalid_name["atlas"]["error"]
    assert not (ATLAS / "A" / "中文_Atlas").exists()

    new_root = ATLAS / "NewAtlas01"
    new_child = ATLAS / "A" / "Atlas02"
    for path in (new_root, new_child):
        if path.exists():
            import shutil
            shutil.rmtree(path)
    fixture()
    created = run(exe, "new_directory_valid", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS)},
        {"frame": 4, "op": "atlas-new-directory", "path": str(ATLAS), "name": "NewAtlas01"},
    ], frames=20)
    assert new_root.is_dir()
    assert Path(created["atlas"]["selectedDir"]).resolve() == new_root.resolve()
    assert str(new_root) in created["atlas"]["expandedDirectories"]
    assert new_root.resolve() in {Path(path).resolve() for path in created["atlas"]["atlasDirs"]}

    created_child = run(exe, "new_directory_nested", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 4, "op": "atlas-new-directory", "path": str(ATLAS / "A"), "name": "Atlas02"},
    ], frames=20)
    assert new_child.is_dir()
    assert Path(created_child["atlas"]["selectedDir"]).resolve() == new_child.resolve()

    duplicate = run(exe, "new_directory_duplicate", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 4, "op": "atlas-new-directory", "path": str(ATLAS / "A"), "name": "Atlas02"},
    ], frames=10)
    assert "目标名称已存在" in duplicate["atlas"]["error"]

    outside = run(exe, "new_directory_outside_root", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 4, "op": "atlas-new-directory", "path": str(EXTERNAL), "name": "Outside01"},
    ], frames=10)
    assert "UIAtlas2 根目录" in outside["atlas"]["error"]
    assert not (EXTERNAL / "Outside01").exists()

    # 搜索只过滤目录树，匹配的嵌套目录会带出父级路径并自动展开。
    searched = run(exe, "nested_directory_search", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 4, "op": "atlas-tree-search", "query": "子目录"},
    ], frames=10)
    assert "atlas-dir:A" in searched["controls"]
    assert "atlas-dir:A\\子目录" in searched["controls"]

    # Search double-click clears the filter and keeps the selected directory in view.
    searched_single = run(exe, "nested_directory_search_select", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 3, "op": "atlas-browser-wait"},
        {"frame": 4, "op": "atlas-tree-search", "query": "子目录"},
    ] + click(6, "atlas-dir:A\\子目录") + [{"frame": 12, "op": "atlas-browser-wait"}], frames=14)
    searched_double = run(exe, "nested_directory_search_double_click", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 3, "op": "atlas-browser-wait"},
        {"frame": 4, "op": "atlas-tree-search", "query": "子目录"},
    ] + double_click(6, "atlas-dir:A\\子目录") + [{"frame": 12, "op": "atlas-browser-wait"}], frames=18)
    assert searched_double["atlas"]["treeSearch"] == ""
    assert str(ATLAS / "A") in searched_double["atlas"]["expandedDirectories"]
    assert "atlas-dir:A\\子目录" in searched_double["controls"]
    # 双击不重复执行：第二次点击（抬起）不得再加载一次目录。
    assert (searched_double["atlas"]["directoryLoads"]
            == searched_single["atlas"]["directoryLoads"]), (
        searched_single["atlas"], searched_double["atlas"])

    # In the normal tree, double-clicking does not reset or move the tree.
    normal_before = run(exe, "nested_directory_normal_before_double_click", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A" / "子目录")},
        {"frame": 3, "op": "atlas-browser-wait"},
    ], frames=8)
    normal_after = run(exe, "nested_directory_normal_double_click", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A" / "子目录")},
        {"frame": 3, "op": "atlas-browser-wait"},
    ] + double_click(4, "atlas-dir:A\\子目录"), frames=12)
    assert normal_after["atlas"]["treeSearch"] == ""
    assert normal_after["atlas"]["expandedDirectories"] == normal_before["atlas"]["expandedDirectories"]
    assert abs(normal_after["atlas"]["treeScrollY"] - normal_before["atlas"]["treeScrollY"]) < 1
    # 双击已选中的目录：不重新加载、不重新定位。
    assert normal_after["atlas"]["directoryLoads"] == normal_before["atlas"]["directoryLoads"], (
        normal_before["atlas"], normal_after["atlas"])
    assert normal_after["atlas"]["selectionReveals"] == normal_before["atlas"]["selectionReveals"]

    # 目录行双击与单击加载次数一致：双击的第二次抬起被 ImGui 抑制（AllowDoubleClick）。
    click_loads = run(exe, "directory_click_loads", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 3, "op": "atlas-browser-wait"},
    ] + click(4, "atlas-dir:A") + [{"frame": 8, "op": "atlas-browser-wait"}], frames=12)
    # Directory selection is committed before the following frame draws. The
    # output-path area remains reserved while the asynchronous scan completes,
    # so the lower controls do not move when the preview arrives.
    assert click_loads["atlas"]["pendingSelectedDir"] == ""
    assert "atlas-output-paths" in click_loads["controls"]
    assert click_loads["controls"]["atlas-output-paths"][3] < click_loads["controls"]["atlas-close"][1]
    double_loads = run(exe, "directory_double_click_loads", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 3, "op": "atlas-browser-wait"},
    ] + double_click(4, "atlas-dir:A") + [{"frame": 12, "op": "atlas-browser-wait"}], frames=16)
    assert (double_loads["atlas"]["directoryLoads"]
            == click_loads["atlas"]["directoryLoads"]), (click_loads["atlas"], double_loads["atlas"])
    assert double_loads["atlas"]["expandedDirectories"] == click_loads["atlas"]["expandedDirectories"]
    assert double_loads["atlas"]["selectionReveals"] == click_loads["atlas"]["selectionReveals"]
    assert abs(double_loads["atlas"]["treeScrollY"] - click_loads["atlas"]["treeScrollY"]) < 1

    # 点击/双击已选中目录不清空已选图片，也不重复刷新缩略图。
    selected_before = run(exe, "selected_directory_baseline", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 3, "op": "atlas-browser-wait"},
        {"frame": 4, "op": "atlas-select-image", "path": str(ATLAS / "A" / "图集根.png")},
    ], frames=12)
    selected_after = run(exe, "selected_directory_double_click", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(ATLAS / "A")},
        {"frame": 3, "op": "atlas-browser-wait"},
        {"frame": 4, "op": "atlas-select-image", "path": str(ATLAS / "A" / "图集根.png")},
    ] + double_click(6, "atlas-dir:A"), frames=16)
    assert selected_after["atlas"]["selectedImage"].endswith("图集根.png"), selected_after["atlas"]
    assert selected_after["atlas"]["selectedImage"] == selected_before["atlas"]["selectedImage"]
    assert selected_after["atlas"]["directoryLoads"] == selected_before["atlas"]["directoryLoads"]
    assert selected_after["atlas"]["selectionReveals"] == selected_before["atlas"]["selectionReveals"]

    # 过滤态双击：清空过滤、保留选中项、重新展开其路径，且不把选中项移到视口中间。
    filter_before = run(exe, "clear_filter_position_baseline", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 4, "op": "atlas-tree-search", "query": "滚动"},
    ], frames=12)
    filter_after = run(exe, "clear_filter_keeps_position", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 4, "op": "atlas-tree-search", "query": "滚动"},
    ] + double_click(6, "atlas-dir:Z滚动\\D05"), frames=18)
    assert filter_after["atlas"]["treeSearch"] == ""
    assert filter_after["atlas"]["selectedDir"].endswith("D05"), filter_after["atlas"]
    assert str(ATLAS / "Z滚动") in filter_after["atlas"]["expandedDirectories"]
    # 关键判据：双击路径不请求居中定位。清过滤后兄弟节点会插到选中行上方，
    # 滚动会补偿这个插入量，使选中行停在双击前的视口位置。
    assert (filter_after["atlas"]["selectionReveals"]
            == filter_before["atlas"]["selectionReveals"]), (filter_before["atlas"], filter_after["atlas"])
    before_row = filter_before["controls"]["atlas-dir:Z滚动\\D05"]
    before_tree = filter_before["controls"]["atlas-directory-tree"]
    after_row = filter_after["controls"]["atlas-dir:Z滚动\\D05"]
    after_tree = filter_after["controls"]["atlas-directory-tree"]
    assert abs((after_row[1] - after_tree[1]) - (before_row[1] - before_tree[1])) <= 1, (
        before_tree, before_row, after_tree, after_row)
    # 视口内的行走锚点恢复，同样记一次定位；位置断言在上面。
    assert (filter_after["atlas"]["edgeReveals"]
            == filter_before["atlas"]["edgeReveals"] + 1), (filter_before["atlas"], filter_after["atlas"])

    # 过滤态双击搜索结果项：清过滤后选中行在整棵树里可能落在视口外，必须被滚入视口
    # （贴边滚动：只滚到能看见，不居中）。
    revealed = run(exe, "filtered_double_click_reveals_row", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 4, "op": "atlas-tree-search", "query": "D3"},
    ] + double_click(6, "atlas-dir:Z滚动\\D30"), frames=20)
    revealed_atlas = revealed["atlas"]
    assert revealed_atlas["treeSearch"] == ""
    assert revealed_atlas["selectedDir"].endswith("D30"), revealed_atlas
    assert str(ATLAS / "Z滚动") in revealed_atlas["expandedDirectories"]
    row = revealed["controls"]["atlas-dir:Z滚动\\D30"]
    tree = revealed["controls"]["atlas-directory-tree"]
    assert tree[1] <= row[1] and row[3] <= tree[3], (tree, row)
    assert revealed_atlas["treeScrollY"] > 0, revealed_atlas
    assert revealed_atlas["edgeReveals"] >= 1, revealed_atlas
    assert revealed_atlas["selectionReveals"] == filter_before["atlas"]["selectionReveals"], revealed_atlas

    # Real search-box input followed by a result double-click must select the
    # clicked path before the deferred reveal runs. This covers the first-search
    # frame ordering that direct atlas-tree-search actions do not exercise.
    real_search = run(exe, "real_search_then_double_click", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 3, "op": "atlas-browser-wait"},
    ] + search_edit(4, "atlas-tree-search", "D3") +
        double_click(12, "atlas-dir:Z滚动\\D30") +
        [{"frame": 18, "op": "atlas-browser-wait"}] +
        search_edit(20, "atlas-tree-search", "D3") +
        double_click(28, "atlas-dir:Z滚动\\D30"), frames=44)
    real_search_atlas = real_search["atlas"]
    assert real_search_atlas["selectedDir"].endswith("Z滚动\\D30"), real_search_atlas
    assert str(ATLAS / "Z滚动") in real_search_atlas["expandedDirectories"]
    real_row = real_search["controls"]["atlas-dir:Z滚动\\D30"]
    real_tree = real_search["controls"]["atlas-directory-tree"]
    assert real_tree[1] <= real_row[1] and real_row[3] <= real_tree[3], (real_tree, real_row)
    assert real_search_atlas["directoryLoads"] == 2, real_search_atlas

    # 根目录是浏览锚点，不能直接走右键兼容打包流程。
    root_start = run(exe, "root_directory_start", [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 4, "op": "atlas-select-dir", "path": str(ATLAS)},
        {"frame": 6, "op": "atlas-start"},
    ], frames=10)
    assert root_start["atlas"]["starts"] == 0
    assert "请选择 UIAtlas2 下的图集源目录" in root_start["atlas"]["error"]

    # 大目录首次打开只排队当前视口附近的缩略图，GPU 上传也按帧限额。
    fixture()
    perf_dir = ATLAS / "性能目录"
    perf_dir.mkdir(parents=True, exist_ok=True)
    for index in range(80):
        image(perf_dir / (f"{index:03d}.png"), (index % 255, 80, 150, 255), (32, 24))
    lazy = run(exe, "thumbnail_lazy_loading", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(perf_dir)},
        {"frame": 3, "op": "atlas-browser-wait"},
    ], frames=5)
    assert lazy["atlas"]["atlasImages"] and len(lazy["atlas"]["atlasImages"]) == 80
    # The worker can complete between two fixed frames; keep the assertion on
    # the bounded lazy-upload window rather than a single-frame scheduling detail.
    assert lazy["atlas"]["thumbnailLoaded"] <= 6, lazy["atlas"]
    assert lazy["atlas"]["thumbnailQueued"] < 80, lazy["atlas"]
    thumbnail_selection_regression(exe)
    thumbnail_open_directory_regression(exe)
    navigation_regression(exe)
    thumbnail_navigation_regression(exe)
    folder_thumbnail_menu_regression(exe)
    thumbnail_layout_stability_regression(exe)
    print("All atlas editor checks passed.", flush=True)


if __name__ == "__main__":
    main()
