"""Keep atlas status/progress beside the buttons and reclaim its rows for paths."""
import argparse
from itertools import product
from pathlib import Path

import gui_atlas_editor as editor


FIXED_CONTROLS = (
    "atlas-directory-tree", "atlas-editor-thumbnails", "atlas-preview",
    "atlas-output-paths", "atlas-footer-message-area", "atlas-start", "atlas-close",
)


def assert_stable(data, label="footer", constrained=False):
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
        row = controls["atlas-footer-message-area"]
        start = controls["atlas-start"]
        close = controls["atlas-close"]
        assert controls["atlas-output-paths"][3] < row[1]
        assert row[1] == start[1] == close[1]
        assert row[3] == start[3] == close[3]
        assert row[2] < start[0] and start[2] < close[0]
        for key in ("atlas-progress", "atlas-footer-result", "atlas-footer-message"):
            if key in controls:
                rect = controls[key]
                assert row[0] <= rect[0] < rect[2] <= row[2], (key, rect, row)
                assert rect[1] == row[1] and rect[3] == row[3], (key, rect, row)
        assert 0 < bounds[3] - start[3] < start[3] - start[1]
    for sample in data["atlas"]["layoutSamples"]:
        paths = baseline["atlas-output-paths"]
        path_height = paths[3] - paths[1]
        desired = sample["basePathHeight"] + sample["reclaimedHeight"]
        if constrained:
            # A larger outer margin can leave less than the original path height.
            # The scrollable panel must still fill the space above the footer.
            assert 0 < path_height < desired
            assert 0 < baseline["atlas-footer-message-area"][1] - paths[3] < sample["frameHeight"]
        else:
            assert abs(path_height - desired) <= 1
        assert baseline["atlas-start"][3] - baseline["atlas-start"][1] == sample["frameHeight"]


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
    atlas_folder = project / "UIAtlas2" / "Pack"
    atlas_folder.mkdir(exist_ok=True)
    editor.image(atlas_folder / "图片.png", (40, 100, 180, 255))
    long_message = "处理图片：\n" + "很长的中文目录/" * 80 + "图片.png"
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
    for mode, directory in (("texture", folder), ("pack", atlas_folder)):
        for scale, size in product((1, 1.5, 2), ((1600, 1200), (1000, 760))):
            actions = [
                {"frame": 1, "op": "viewport-size", "width": size[0], "height": size[1]},
                {"frame": 2, "op": "atlas-editor-open", "directory": str(directory)},
                {"frame": 3, "op": "atlas-browser-wait"},
            ]
            for index, state in enumerate(states):
                presentation = {**state}
                if mode == "pack" and presentation.get("running", True):
                    presentation['total'] = 6
                actions.append({"frame": 12 + index * 12, "op": "atlas-editor-layout-state", **presentation})
            actions += [
                {"frame": 38, "op": "hover", "target": "atlas-footer-message-area"},
                {"frame": 40, "op": "wheel", "ticks": -3},
                {"frame": 74, "op": "hover", "target": "atlas-footer-message-area"},
            ]
            actions += [{"frame": frame, "op": "atlas-checkpoint", "label": "footer"}
                        for frame in range(10, 108)]
            data = editor.run(exe, f"footer_states_{mode}_{scale}_{size[0]}",
                              sorted(actions, key=lambda a: a["frame"]), frames=110,
                              extra=("--ui-scale", str(scale)), project=project)
            assert_stable(data, constrained=scale == 2 and size[0] == 1000)
            long_samples = [s for s in data["atlas"]["layoutSamples"] if s["message"] == long_message]
            assert long_samples and all(s["truncated"] for s in long_samples), long_samples
            progress_label = "阶段 2/6" if mode == "pack" else "1 / 3"
            assert any(s["tooltipText"] == progress_label + "\n" + long_message for s in long_samples), long_samples
            active = [s for s in long_samples if s['progressLabel']]
            if mode == 'pack':
                assert all(abs(s['progressFraction'] - 1 / 6) < 1e-6 for s in active), active
                offsets = [s['highlightOffset'] for s in active]
                assert min(offsets) >= 1 / 6 - 1e-6 and max(offsets) < 2 / 6, offsets
                assert max(offsets) - min(offsets) > 1e-4, offsets
            else:
                assert all(s['highlightOffset'] == -1 for s in active), active
            assert any(s["tooltipText"].endswith(long_message) and
                       "失败 1" in s["tooltipText"] for s in long_samples), long_samples
            if scale == 2 and size[0] == 1000:
                assert any(s["tooltipScrollMaxY"] > 0 and s["tooltipScrollY"] > 0
                           for s in long_samples), long_samples

    # Every phase advances once; terminal states stop the animation and a new
    # task starts at phase one even after success, failure or cancellation.
    progress_states = [dict(stage=f'阶段测试{done}', done=done, total=6) for done in range(6)] + [
        {'running': False, 'result': {'ok': True, 'completed': 15}},
        {'stage': '成功后重试', 'done': 0, 'total': 6},
        {'running': False, 'result': {'ok': False, 'error': '打包失败'}},
        {'stage': '失败后重试', 'done': 0, 'total': 6},
        {'running': False, 'result': {'cancelled': True, 'error': '任务已取消'}},
        {'stage': '取消后重试', 'done': 0, 'total': 6},
    ]
    actions = [{'frame': 2, 'op': 'atlas-editor-open', 'directory': str(atlas_folder)},
               {'frame': 3, 'op': 'atlas-browser-wait'}]
    actions += [{'frame': 12 + index * 12, 'op': 'atlas-editor-layout-state', **state}
                for index, state in enumerate(progress_states)]
    progress = editor.run(exe, 'footer_pack_phase_progress', actions, frames=160, project=project)
    samples = progress['atlas']['layoutSamples']
    fractions = []
    for done in range(6):
        phase = [s for s in samples if s['message'] == f'阶段测试{done}']
        assert phase and all(s['progressLabel'] == f'阶段 {done + 1}/6' for s in phase), phase
        assert all(abs(s['progressFraction'] - done / 6) < 1e-6 for s in phase), phase
        offsets = [s['highlightOffset'] for s in phase]
        assert min(offsets) >= done / 6 - 1e-6 and max(offsets) < (done + 1) / 6, offsets
        assert max(offsets) - min(offsets) > 1e-4, offsets
        fractions.append(phase[0]['progressFraction'])
    assert fractions == sorted(fractions) and fractions[-1] < 1, fractions
    inactive = [s for s in samples if not s['progressLabel']]
    assert inactive and all(s['highlightOffset'] == -1 for s in inactive), inactive
    for message in ('成功后重试', '失败后重试', '取消后重试'):
        restarted = [s for s in samples if s['message'] == message]
        assert restarted and all(s['progressLabel'] == '阶段 1/6' and s['progressFraction'] == 0
                                 and s['highlightOffset'] >= 0 for s in restarted), restarted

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
    print("PASS single-row footer, expanded paths, full tooltips and repeated empty conversions", flush=True)


if __name__ == "__main__":
    main()
