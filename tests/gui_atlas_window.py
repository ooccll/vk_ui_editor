"""Atlas browser follows host resizing without overriding manual adjustments."""
import argparse
from pathlib import Path

import gui_atlas_editor as editor


def rect_size(rect):
    return rect[2] - rect[0], rect[3] - rect[1]


def checkpoint(frame, label):
    return {"frame": frame, "op": "atlas-checkpoint", "label": label}


def check_layout(sample):
    bounds, controls = sample["atlas"]["dialogBounds"], sample["controls"]
    for key in ("atlas-directory-tree", "atlas-editor-thumbnails", "atlas-preview",
                "atlas-output-paths", "atlas-footer-message-area", "atlas-start", "atlas-close"):
        left, top, right, bottom = controls[key]
        assert bounds[0] <= left < right <= bounds[2], (key, bounds, controls[key])
        assert bounds[1] <= top < bottom <= bounds[3], (key, bounds, controls[key])
    row, start, close = (controls[key] for key in
                         ("atlas-footer-message-area", "atlas-start", "atlas-close"))
    assert row[1] == start[1] == close[1] and row[3] == start[3] == close[3]
    assert row[2] < start[0] and start[2] < close[0]
    assert controls["atlas-output-paths"][3] < row[1]
    if "atlas-progress" in controls:
        progress = controls["atlas-progress"]
        assert progress[1] == start[1] and progress[3] == start[3]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=editor.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    game = editor.OUT / "WindowProject"
    project = game / "tools/CocosCreator/project"
    (project / "assets/Prefab").mkdir(parents=True, exist_ok=True)
    atlas_dir = project / "UIAtlas2/Pack"
    texture_dir = game / "client/mui/Texture/Images"
    for directory in (atlas_dir, texture_dir):
        directory.mkdir(parents=True, exist_ok=True)
        editor.image(directory / "图片.png", (80, 120, 200, 255))
    for mode, directory in (("pack", atlas_dir), ("texture", texture_dir)):
        for scale in (1, 1.5, 2):
            actions = [
                {"frame": 1, "op": "viewport-size", "width": 1600 * scale, "height": 1000 * scale},
                {"frame": 2, "op": "atlas-editor-open", "directory": str(directory)},
                {"frame": 3, "op": "atlas-browser-wait"},
                checkpoint(12, "opened"),
                {"frame": 14, "op": "window-size", "name": "打包图集", "width": 1100 * scale, "height": 800 * scale},
                {"frame": 15, "op": "window-position", "name": "打包图集", "x": 80 * scale, "y": 60 * scale},
                checkpoint(20, "manual"), checkpoint(25, "manual_preserved"),
                {"frame": 27, "op": "atlas-editor-layout-state", "stage": "正在打包图集", "done": 1, "total": 3},
                {"frame": 28, "op": "viewport-size", "width": 1800 * scale, "height": 1100 * scale},
                checkpoint(36, "grown"),
                {"frame": 38, "op": "viewport-size", "width": 1200 * scale, "height": 800 * scale},
                checkpoint(46, "shrunk"),
                {"frame": 48, "op": "maximize-window"}, checkpoint(60, "maximized"),
                {"frame": 62, "op": "restore-window"}, checkpoint(74, "restored"),
                {"frame": 76, "op": "atlas-editor-layout-state", "running": False,
                 "result": {"ok": True, "completed": 3}},
                *editor.click(80, "atlas-close"),
                {"frame": 84, "op": "atlas-editor-open", "directory": str(directory)},
                {"frame": 85, "op": "atlas-browser-wait"}, checkpoint(94, "reopened"),
            ]
            data = editor.run(exe, f"window_follow_{mode}_{scale}", actions, frames=96,
                              extra=("--ui-scale", str(scale)), project=project)
            samples = {event["label"]: event for event in data["events"] if event["op"] == "atlas-checkpoint"}
            for label, sample in samples.items():
                check_layout(sample)
                bounds = sample["atlas"]["dialogBounds"]
                if label.startswith("manual"):
                    expected = [80 * scale, 60 * scale, 1180 * scale, 860 * scale]
                else:
                    work = sample["workBounds"]
                    margin = 16 * scale
                    expected = [work[0] + margin, work[1] + margin, work[2] - margin, work[3] - margin]
                assert all(abs(a - b) <= 1 for a, b in zip(bounds, expected)), (mode, scale, label, bounds, expected)
            assert samples["maximized"]["maximized"] and not samples["restored"]["maximized"]
            assert samples["restored"]["workBounds"] == samples["shrunk"]["workBounds"]
            opened, grown = (samples[label]["controls"] for label in ("opened", "grown"))
            assert rect_size(samples["grown"]["atlas"]["dialogBounds"])[0] > 1320 * scale
            assert rect_size(samples["grown"]["atlas"]["dialogBounds"])[1] > 880 * scale
            assert rect_size(grown["atlas-editor-thumbnails"])[1] > rect_size(opened["atlas-editor-thumbnails"])[1]
            assert rect_size(grown["atlas-output-paths"])[1] == rect_size(opened["atlas-output-paths"])[1]
    print("PASS atlas host resizing, maximize/restore, manual adjustment and reopening", flush=True)


if __name__ == "__main__":
    main()
