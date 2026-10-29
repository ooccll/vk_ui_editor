"""The atlas toolbar stays fixed while only the thumbnail content scrolls."""
import argparse
from pathlib import Path

import gui_atlas_editor as editor


TOOLBAR = ("atlas-view-grid", "atlas-view-list", "atlas-thumbnail-minus",
           "atlas-thumbnail-size", "atlas-thumbnail-plus", "atlas-add-files")


def checkpoint(frame, label):
    return {"frame": frame, "op": "atlas-checkpoint", "label": label}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=editor.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    project = editor.OUT / "ToolbarProject/tools/CocosCreator/project"
    (project / "assets/Prefab").mkdir(parents=True, exist_ok=True)
    external = editor.OUT / "ToolbarExternal"
    external.mkdir(exist_ok=True)
    for name in ("added.png", "dropped.png"):
        editor.image(external / name, (60, 140, 200, 255))
    cases = [(scale, grid, False) for scale in (1, 1.5, 2) for grid in (True, False)]
    cases.append((2, True, True))
    for scale, grid, narrow in cases:
        label = f"toolbar_{scale}_{grid}_{narrow}"
        folder = project / "UIAtlas2" / label
        folder.mkdir(parents=True, exist_ok=True)
        for name in ("added.png", "dropped.png"):
            (folder / name).unlink(missing_ok=True)
        for index in range(120):
            editor.image(folder / f"image{index:03d}.png", (80, 120, 180, 255))
        size = (1400, 1200) if narrow else (1600 * scale, 1000 * scale)
        actions = [
            {"frame": 1, "op": "viewport-size", "width": size[0], "height": size[1]},
            {"frame": 2, "op": "atlas-editor-open", "directory": str(folder)},
            {"frame": 3, "op": "atlas-browser-wait"},
            {"frame": 6, "op": "atlas-view", "grid": grid, "thumbnailSize": 96},
            checkpoint(12, "before"),
            {"frame": 14, "op": "hover", "target": "atlas-thumbnail-content"},
            {"frame": 16, "op": "wheel", "ticks": -8}, checkpoint(24, "scrolled"),
            {"frame": 26, "op": "hover", "target": "atlas-view-grid"},
            {"frame": 28, "op": "wheel", "ticks": -4}, checkpoint(36, "toolbar_wheel"),
            *editor.click(40, "atlas-thumbnail-plus"), checkpoint(42, "plus"),
            *editor.click(44, "atlas-thumbnail-minus"), checkpoint(46, "minus"),
            *editor.click(48, "atlas-view-list" if grid else "atlas-view-grid"), checkpoint(56, "switched"),
            *editor.click(60, "atlas-view-grid" if grid else "atlas-view-list"),
            {"frame": 66, "op": "atlas-choice", "paths": [str(external / "added.png")]},
            *editor.click(68, "atlas-add-files"),
            {"frame": 74, "op": "atlas-browser-wait"}, checkpoint(78, "added"),
            {"frame": 82, "op": "drop-files", "target": "atlas-thumbnail-content", "paths": [str(external / "dropped.png")]},
            {"frame": 86, "op": "atlas-browser-wait"}, checkpoint(94, "dropped"),
        ]
        data = editor.run(exe, label, actions, frames=98, extra=("--ui-scale", str(scale)), project=project)
        samples = {event["label"]: event for event in data["events"] if event["op"] == "atlas-checkpoint"}
        fixed = {key: samples["before"]["controls"][key] for key in TOOLBAR}
        for sample in samples.values():
            controls, state = sample["controls"], sample["atlas"]
            assert {key: controls[key] for key in TOOLBAR} == fixed, (label, sample["label"])
            assert state["thumbnailPaneScrollY"] == 0, state
            pane, content, toolbar = (controls[key] for key in
                ("atlas-editor-thumbnails", "atlas-thumbnail-content", "atlas-thumbnail-toolbar"))
            assert pane[0] <= content[0] < content[2] <= pane[2]
            assert pane[1] <= toolbar[1] < toolbar[3] < content[1] < content[3] <= pane[3]
        before, scrolled = samples["before"]["atlas"], samples["scrolled"]["atlas"]
        assert before["thumbnailScrollMaxY"] > 0 and scrolled["thumbnailScrollY"] > before["thumbnailScrollY"]
        assert samples["toolbar_wheel"]["atlas"]["thumbnailScrollY"] == scrolled["thumbnailScrollY"]
        key = "atlas-thumbnail:" + str(folder / "image000.png")
        assert samples["scrolled"]["controls"][key][1] < samples["before"]["controls"][key][1]
        assert samples["plus"]["atlas"]["thumbnailSize"] == 104
        assert samples["minus"]["atlas"]["thumbnailSize"] == 96
        assert samples["switched"]["atlas"]["gridView"] != grid
        assert samples["dropped"]["atlas"]["gridView"] == grid
        assert (folder / "added.png").read_bytes() == (external / "added.png").read_bytes()
        assert (folder / "dropped.png").read_bytes() == (external / "dropped.png").read_bytes()
        if narrow:
            assert fixed["atlas-add-files"][1] > fixed["atlas-view-grid"][3]
    print("PASS fixed atlas toolbar, grid/list scrolling, wrapped toolbar, add and drop", flush=True)


if __name__ == "__main__":
    main()
