#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""验证 GUI 选中节点后悬停另一个节点时的控件/视觉测距叠加。"""

import math

from gui_preview_zoom import OUT, ROOT, prepare_fixture, preview_view, run


def alt_h(frame):
    return [{"frame": frame, "op": "key", "key": "alt", "down": True},
            {"frame": frame, "op": "key", "key": "h", "down": True},
            {"frame": frame + 1, "op": "key", "key": "h", "down": False},
            {"frame": frame + 1, "op": "key", "key": "alt", "down": False}]


def tree_click(frame, target):
    return [{"frame": frame - 1, "op": "hover", "target": target, "x": 0.5},
            {"frame": frame, "op": "click", "target": target, "x": 0.5},
            {"frame": frame + 1, "op": "release", "target": target, "x": 0.5}]


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    prepare_fixture()

    exe = ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe"
    baseline = run(exe, "measurement_baseline", frames=5)
    canvas = preview_view(baseline)
    cx = (canvas[0] + canvas[2]) / 2.0
    cy = (canvas[1] + canvas[3]) / 2.0
    zoom = baseline["zoom"]
    width, height = baseline["imageSize"]
    origin = (cx - width * zoom / 2.0, cy - height * zoom / 2.0)
    # fixture 的 Root 与 Secondary 在中心重叠；选中 Root，再移到 Secondary 的右侧。
    # 避开默认开启的移动轴（中心水平线），以免其拦截节点悬停。
    hover = (round(origin[0] + 850 * zoom), round(origin[1] + 440 * zoom))
    # 「显示间距」默认关闭，先 Alt+H 打开，才画控件/视觉测距。
    report = run(
        exe,
        "measurement_overlap",
        point=hover,
        actions=alt_h(1) + [{"frame": 1, "op": "inspect", "id": 1},
            {"frame": 3, "op": "bounds-pixel-oracle", "node": 1, "kind": "visual", "renderer": "gpu"},
            {"frame": 3, "op": "bounds-pixel-oracle", "node": 8, "kind": "visual", "renderer": "gpu"}],
        frames=6,
    )
    measurement = report["measurement"]
    assert measurement["active"]
    assert measurement["source"] == "canvas"
    assert measurement["enabled"]
    assert measurement["selected"]["name"] == "Root"
    assert measurement["hovered"]["name"] == "Secondary"
    assert measurement["visualDifferent"]

    control = measurement["control"]
    assert len(control) == 4, control
    assert sum(math.isclose(item["px"], 16.02, abs_tol=0.05) for item in control) == 2, control
    assert sum(math.isclose(item["px"], 0.0, abs_tol=0.05) for item in control) == 2, control

    visual = measurement["visual"]
    assert len(visual) == 3, visual
    # Compare to independently rendered pixels of the active text backend;
    # the former fixed 4px value described only the FreeType glyphs.
    oracles = [e["bounds"] for e in report["events"] if e["op"] == "bounds-pixel-oracle"]
    assert measurement["selectedVisual"] == oracles[0], (measurement, oracles)
    assert measurement["hoveredVisual"] == oracles[1], (measurement, oracles)
    top_gap = abs(oracles[1]["top"] - oracles[0]["top"])
    assert any(math.isclose(item["px"], top_gap, abs_tol=0.05) for item in visual), visual
    assert sum(math.isclose(item["px"], 16.0, abs_tol=0.05) for item in visual) == 2, visual

    # 节点树悬停：在树里选中 Root，再悬停 Secondary 行，应给出与画布同口径的控件/视觉测距。
    tree = run(
        exe,
        "measurement_tree_hover",
        actions=alt_h(1) + tree_click(4, "node:1") + tree_click(8, "node-arrow:1") + [
            {"frame": 11, "op": "hover", "target": "node:8"}],
        frames=16,
    )
    tree_measure = tree["measurement"]
    assert tree_measure["active"] and tree_measure["source"] == "tree", tree_measure
    assert tree_measure["selected"]["name"] == "Root"
    assert tree_measure["hovered"]["name"] == "Secondary"
    assert len(tree_measure["control"]) == len(control), tree_measure
    assert len(tree_measure["visual"]) == len(visual), tree_measure

    # 显式 AI 接口与真实界面的控件/视觉测距使用相同边界和算法。
    explicit = run(exe, "measurement_explicit_parity", actions=[
        {"frame": 2, "op": "ai-test-begin"},
        {"frame": 4, "op": "ai-test-call", "tool": "prefab_execute_command", "args": {
            "command": "measure.get", "parameters": {"a": {"id": 1}, "b": {"id": 8}}}}
    ], frames=9)
    result = next(e["result"] for e in explicit["events"] if e["op"] == "ai-test-call")
    assert result["ok"], result
    pair = result["measurement"]
    assert pair["source"] == "explicit" and not pair["enabled"], pair
    for field in ("control", "visual", "selectedControl", "hoveredControl", "selectedVisual", "hoveredVisual"):
        assert pair[field] == measurement[field], (field, pair, measurement)

    # 「显示间距」默认关闭：即使存在有效的选中/悬停配对也不画，并把关闭状态持久化到会话。
    # （Alt+H 打开的方向由上面的 measurement_overlap 覆盖。）
    state = OUT / "measurement_spacing_session.json"
    state.unlink(missing_ok=True)
    off = run(
        exe,
        "measurement_spacing_off",
        point=hover,
        actions=[{"frame": 1, "op": "inspect", "id": 1}]
        + [{"frame": 9, "op": "save-session"}],
        frames=12,
        state=state,
    )
    assert off["showSpacing"] is False, off["showSpacing"]
    # active 表示几何上存在有效配对（回归用例仍要拿到数据）；enabled 才是绘制开关。
    assert off["measurement"]["active"] and not off["measurement"]["enabled"], off["measurement"]
    restored = run(exe, "measurement_spacing_restore", state=state, restore=True)
    assert restored["showSpacing"] is False, restored["showSpacing"]
    print("PASS GUI 节点控件/视觉测距")


if __name__ == "__main__":
    main()
