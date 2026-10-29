"""Keep atlas browser geometry stable across task states and real empty scans."""
import argparse
from pathlib import Path

import gui_atlas_editor as editor


FIXED_CONTROLS = (
    "atlas-directory-tree", "atlas-editor-thumbnails", "atlas-preview",
    "atlas-output-paths", "atlas-footer-message-area", "atlas-start", "atlas-close",
)


def assert_stable(data, label="footer"):
    samples = [e for e in data["events"]
               if e["op"] == "atlas-checkpoint" and e["label"] == label]
    assert len(samples) >= 2, label
    baseline = None
    for sample in samples:
        controls = sample["controls"]
        bounds = sample["atlas"]["dialogBounds"]
        geometry = {key: controls[key] for key in FIXED_CONTROLS}
        geometry["window"] = bounds
        if baseline is None:
            baseline = geometry
        assert geometry == baseline, (label, sample["frame"], baseline, geometry)
        for key in FIXED_CONTROLS:
            left, top, right, bottom = controls[key]
            assert bounds[0] <= left < right <= bounds[2], (key, bounds, controls[key])
            assert bounds[1] <= top < bottom <= bounds[3], (key, bounds, controls[key])
        assert controls["atlas-output-paths"][3] <= controls["atlas-footer-message-area"][1]
        assert controls["atlas-footer-message-area"][3] < controls["atlas-start"][1]
        for key in ("atlas-progress", "atlas-footer-result"):
            if key in controls:
                assert controls["atlas-footer-message-area"][3] <= controls[key][1]
                assert controls[key][3] <= controls["atlas-start"][1], (key, controls[key])
        assert bounds[3] - controls["atlas-start"][3] < 30


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=editor.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    game = editor.OUT / "FooterProject"
    project = game / "tools/CocosCreator/project"
    (project / "assets/Prefab").mkdir(parents=True, exist_ok=True)
    (project / "UIAtlas2").mkdir(exist_ok=True)
    folder = game / "client/mui/Texture/Empty"
    folder.mkdir(parents=True, exist_ok=True)
    long_message = "处理图片：" + "很长的中文目录/" * 80 + "图片.png"
    states = [
        {"running": False},
        {"stage": "检查当前目录的 SVN 变更"},
        {"stage": long_message, "done": 1, "total": 3},
        {"stage": "转换图片", "done": 2, "total": 3},
        {"running": False, "result": {"ok": True, "completed": 3}},
        {"running": False, "result": {"ok": False, "completed": 2, "failed": 1, "error": long_message}},
        {"running": False, "result": {"cancelled": True, "completed": 1, "remaining": 2, "error": "任务已取消"}},
        {"running": False},
    ]
    for scale in (1, 1.5):
        for size in ((1600, 1200), (1000, 760)):
            actions = [
                {"frame": 1, "op": "viewport-size", "width": size[0], "height": size[1]},
                {"frame": 2, "op": "atlas-editor-open", "directory": str(folder)},
                {"frame": 3, "op": "atlas-browser-wait"},
            ]
            for index, state in enumerate(states):
                actions.append({"frame": 12 + index * 12, "op": "atlas-editor-layout-state", **state})
            actions += [
                {"frame": 38, "op": "hover", "target": "atlas-footer-message-area"},
                {"frame": 40, "op": "wheel", "ticks": -3},
            ]
            actions += [{"frame": frame, "op": "atlas-checkpoint", "label": "footer"}
                        for frame in range(10, 108)]
            data = editor.run(exe, f"footer_states_{scale}_{size[0]}",
                              sorted(actions, key=lambda a: a["frame"]), frames=110,
                              extra=("--ui-scale", str(scale)), project=project)
            assert_stable(data)
            long_samples = [s for s in data["atlas"]["layoutSamples"] if s["message"] == long_message]
            assert any(s["scrollMaxY"] > 0 for s in long_samples), long_samples
            assert any(s["scrollY"] > 0 for s in long_samples), long_samples

    # Actual button presses exercise clearing the old result, asynchronous SVN
    # checks, no-op completion, and another press after that result is displayed.
    actions = [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(folder)},
        {"frame": 3, "op": "atlas-browser-wait"},
        *editor.click(14, "atlas-start"),
        {"frame": 18, "op": "atlas-wait"},
        *editor.click(26, "atlas-start"),
        {"frame": 30, "op": "atlas-wait"},
    ]
    actions += [{"frame": frame, "op": "atlas-checkpoint", "label": "footer"} for frame in range(10, 38)]
    data = editor.run(exe, "footer_empty_repeated_clicks", sorted(actions, key=lambda a: a["frame"]),
                      frames=40, project=project)
    assert_stable(data)
    assert data["atlas"]["result"]["completed"] == 0, data["atlas"]
    assert data["atlas"]["starts"] == 0, data["atlas"]
    assert "当前目录没有需要转换的图片" in data["atlas"]["textureNotice"]
    print("PASS footer geometry, long-message scrolling and repeated empty conversions", flush=True)


if __name__ == "__main__":
    main()
