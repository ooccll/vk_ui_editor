#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""GUI 画布「默认悬停项（点击将选中的节点）」选取规则对拍。

默认：(-面积, 层级深度, 绘制顺序, node_id)。
勾选优先选可见渲染节点时沿用 gui.py：
  priority = 3（有启用的可渲染组件）/ 2（有启用的可交互组件）/ 1（其他）   —— _preview_node_hit_priority
  候选元组 = (priority, 绘制顺序 draw_order, -面积, 层级深度 depth, node_id)
  默认悬停项 = max(候选元组)                                            —— _preferred_preview_hit_candidate

做法：GUI 侧用 `--hover-batch "sx,sy;sx,sy;..."` 在**当前视图**下把屏幕点换算成文档坐标，
用与界面完全相同的规则算出默认悬停项并打印 doc 坐标与节点名；本脚本用 GUI 报告中实际布局的骨架独立复算同一 doc 坐标下的结果并比对。

已知近似（本题不覆盖）：
  * 骨架的 components 含**未启用**的组件，故 Mask/Graphics/Button 等的优先级可能高估；
    精灵/文本以骨架的 sprite/text 字段为准（这两个字段只在启用时才出现）。
  * draw_order 用骨架的前序遍历序号近似 layout_rects 的下标（两者都是绘制顺序）。

用法：
    python tests/gui_hover_pick_parity.py [prefab ...]
"""
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
GUI = os.path.join(ROOT, "gui_imgui", "build", "vk_ui_editor_debug.exe")
CLI = os.path.join(ROOT, "prefab_preview_c++.exe")
PREFAB_ROOT = "G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab"

DEFAULT_PREFABS = [
    os.path.join(PREFAB_ROOT, "Bag/PanelBag.prefab"),
    os.path.join(PREFAB_ROOT, "Public/PanelLeftBag.prefab"),
]

RENDER_COMPS = {
    "cc.Sprite", "cc.Label", "cc.RichText", "cc.Mask", "cc.Graphics", "cc.ParticleSystem",
    "cc.ParticleSystem3D", "cc.TiledMap", "cc.VideoPlayer", "cc.WebView", "sp.Skeleton",
    "dragonBones.ArmatureDisplay",
}
INTERACT_COMPS = {
    "cc.Button", "cc.Toggle", "cc.EditBox", "cc.ScrollView", "cc.Slider", "cc.PageView",
    "cc.Scrollbar", "cc.ProgressBar",
}


def hit_priority(entry):
    comps = [c for c in (entry.get("components") or []) if isinstance(c, str)]
    render = entry.get("sprite") is not None or entry.get("text") is not None
    interact = False
    for c in comps:
        if c in RENDER_COMPS:
            render = True
        if c in INTERACT_COMPS:
            interact = True
    if render:
        return 3
    if interact:
        return 2
    return 1


def flatten(skeleton):
    """前序遍历，得到 (path, entry, order)；order 即绘制顺序的近似。"""
    out = []

    def walk(entry, path, order):
        e = dict(entry)
        e["_order"] = order[0]
        e["_depth"] = len(path) - 1
        e["_path"] = tuple(path)
        b = entry.get("bounds") or {}
        e["_l"] = float(b.get("left", 0) or 0)
        e["_t"] = float(b.get("top", 0) or 0)
        e["_r"] = e["_l"] + float(b.get("width", 0) or 0)
        e["_b"] = e["_t"] + float(b.get("height", 0) or 0)
        out.append(e)
        order[0] += 1
        for i, child in enumerate(entry.get("children") or []):
            walk(child, path + [i], order)

    walk(skeleton, [0], [0])
    return out


def expected(nodes, dx, dy, prefer=False):
    cands = [n for n in nodes
             if n.get("effectiveVisible")
             and n["_r"] > n["_l"] and n["_b"] > n["_t"]
             and n["_l"] <= dx <= n["_r"] and n["_t"] <= dy <= n["_b"]]
    if not cands:
        return "(none)", 0
    def rank(n):
        area = (n["_r"] - n["_l"]) * (n["_b"] - n["_t"])
        tail = (n["_depth"], str(n.get("itemIndex", "")))
        return ((hit_priority(n), n["_order"], -area) + tail if prefer else
                (-area, n["_depth"], n["_order"], tail[-1]))
    best = max(cands, key=rank)
    return best.get("name", "?"), len(cands)


def gui_batch(prefab, points, ui_scale="1", prefer=False):
    spec = ";".join("%d,%d" % p for p in points)
    os.makedirs(os.path.join(ROOT, "tests", "out"), exist_ok=True)
    report = os.path.join(ROOT, "tests", "out", "hover_probe.json")
    out = subprocess.run([GUI, "--shot", os.path.join(ROOT, "tests", "out", "hover_probe.png"),
                          "--shot-frames", "2", "--ui-scale", ui_scale, "--no-state",
                          "--no-auto-index", "--edit-report", report,
                          "--preview-state", json.dumps({"prefer_visible_renderable": prefer}),
                          "--open", prefab, "--hover-batch", spec],
                         capture_output=True, text=True, encoding="utf-8",
                         errors="replace").stdout
    rows = []
    for line in out.splitlines():
        m = re.match(r"hover-batch screen=(\S+) doc=(\S+) cands=(\d+) preferred=(.*)$", line.strip())
        if m:
            rows.append(m.groups())
    with open(report, encoding="utf-8") as f:
        nodes = flatten(json.load(f)["skeleton"])
    return rows, nodes


def main():
    prefabs = sys.argv[1:] or DEFAULT_PREFABS
    failed = 0
    total = 0
    for prefab, prefer in [(p, mode) for p in prefabs for mode in (False, True)]:
        # 画布区域内取一批屏幕点（与 UI 尺寸无关地覆盖图片区域）
        points = [(sx, sy) for sy in range(280, 640, 60) for sx in range(380, 1060, 60)]
        rows, nodes = gui_batch(prefab, points, prefer=prefer)
        if len(rows) != len(points):
            print("[FAIL] %s：GUI 返回 %d 行，期望 %d 行" % (os.path.basename(prefab),
                                                            len(rows), len(points)))
            failed += 1
            continue
        mism = []
        for (_, doc, _, preferred), (sx, sy) in zip(rows, points):
            dx, dy = (float(v) for v in doc.split(","))
            exp_name, _ = expected(nodes, dx, dy, prefer)
            total += 1
            if exp_name != preferred:
                mism.append((sx, sy, round(dx, 1), round(dy, 1), exp_name, preferred))
        print("%s %-28s 比对 %d 个点，不一致 %d" % ("OK  " if not mism else "FAIL",
                                                os.path.basename(prefab) + (" [render]" if prefer else " [bounds]"), len(points), len(mism)))
        for row in mism[:6]:
            print("      screen=%s,%s doc=%s,%s  expect=%s  gui=%s" % row)
        if mism:
            failed += 1
    print("\n[%s] 默认悬停项对拍：%d 个点，%d 个 prefab 失败"
          % ("OK" if failed == 0 else "FAILED", total, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
