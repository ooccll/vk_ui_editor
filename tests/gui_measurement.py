#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""验证 GUI 选中节点后悬停另一个节点时的控件/视觉测距叠加。"""

import math

from gui_preview_zoom import OUT, ROOT, prepare_fixture, run


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    prepare_fixture()

    exe = ROOT / "gui_imgui" / "build" / "prefab_gui_imgui.exe"
    baseline = run(exe, "measurement_baseline", frames=5)
    canvas = baseline["controls"]["preview-canvas"]
    cx = (canvas[0] + canvas[2]) / 2.0
    cy = (canvas[1] + canvas[3]) / 2.0
    zoom = baseline["zoom"]
    width, height = baseline["imageSize"]
    origin = (cx - width * zoom / 2.0, cy - height * zoom / 2.0)
    # fixture 的 Root 与 Secondary 在中心重叠；选中 Root，再移到 Secondary 的右侧。
    hover = (round(origin[0] + 850 * zoom), round(origin[1] + 450 * zoom))
    report = run(
        exe,
        "measurement_overlap",
        point=hover,
        actions=[{"frame": 1, "op": "inspect", "id": 1}],
        frames=6,
    )
    measurement = report["measurement"]
    assert measurement["active"]
    assert measurement["selected"]["name"] == "Root"
    assert measurement["hovered"]["name"] == "Secondary"
    assert measurement["visualDifferent"]

    control = measurement["control"]
    assert len(control) == 4, control
    assert sum(math.isclose(item["px"], 16.02, abs_tol=0.05) for item in control) == 2, control
    assert sum(math.isclose(item["px"], 0.0, abs_tol=0.05) for item in control) == 2, control

    visual = measurement["visual"]
    assert len(visual) == 3, visual
    assert any(math.isclose(item["px"], 4.0, abs_tol=0.05) for item in visual), visual
    assert sum(math.isclose(item["px"], 16.0, abs_tol=0.05) for item in visual) == 2, visual
    print("PASS GUI 节点控件/视觉测距")


if __name__ == "__main__":
    main()
