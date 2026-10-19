#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""GUI 画布「线框 / 名称」叠加的**选取逻辑**对拍（近似功能）。

本版线框/名称是画布叠加（不进入渲染图、不影响导出），因此**不比对像素**；
这里比对的是「哪些节点该画什么」——把 renderer.py._render_node 的相关条件用 Python
独立复算一遍，与 GUI 自检输出的 overlay 统计比对：

    outline  : depth > 0 且屏幕宽高 > 4         （WIREFRAME_ACTIVE 描边）
    fills    : 无精灵纹理时按 OVERLAY_COLORS 给 cc.Button/cc.Toggle/cc.ScrollView 铺底
    names    : show_text 且 show_names 且 sw>30 且 sh>12 且非文本节点
               · 组件徽标（前 2 个，排除 Widget/SpriteExt/PrefabInfo/ClearFlag/Sprite）且 sh>18
               · 节点名（sw>50 且 sh>22 且无精灵纹理）

已知近似（本题不覆盖）：
  * 原版把叠加画进渲染图（Pillow draw32 描边 + alpha_composite 铺底 + Pillow 字体）；
    本版用 ImDrawList 叠加，字体/抗锯齿不同，故**不做像素等价声称**；
  * renderer 的 `has_sprite_texture` 指「精灵纹理真的贴上了」，本版近似为
    「有启用的 cc.Sprite 组件且当前在渲染精灵」——若贴图缺失，两者会不一致（会少画底色的差异）。

用法：
    python tests/gui_overlay_stats_parity.py [prefab ...]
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
    os.path.join(PREFAB_ROOT, "Achievement/PanelAchievementContent.prefab"),
]

OVERLAY_COLORS = {"cc.Button", "cc.Toggle", "cc.ScrollView"}
SKIP_BADGE = {"Widget", "SpriteExt", "PrefabInfo", "ClearFlag", "Sprite"}


def expected(skeleton, show_wireframe, show_names, depth=0, acc=None):
    """照 renderer.py 的条件独立复算；返回 (outline, names, fills)。"""
    if acc is None:
        acc = {"outline": 0, "names": 0, "fills": 0}
    if not skeleton.get("effectiveVisible"):
        return acc
    bounds = skeleton.get("bounds") or {}
    sw = float(bounds.get("width", 0) or 0)
    sh = float(bounds.get("height", 0) or 0)
    comps = [c for c in (skeleton.get("components") or []) if isinstance(c, str)]
    has_sprite = skeleton.get("sprite") is not None      # 近似「有精灵纹理」
    has_label = skeleton.get("text") is not None

    if show_wireframe:
        if not has_sprite:
            for c in comps:
                if c in OVERLAY_COLORS:
                    acc["fills"] += 1
        if depth > 0 and sw > 4 and sh > 4:
            acc["outline"] += 1

    if show_names and sw > 30 and sh > 12 and not has_label:
        badges = []
        if sh > 18:
            for c in comps:
                short = c.replace("cc.", "")
                if short in SKIP_BADGE:
                    continue
                badges.append(short)
                if len(badges) >= 2:
                    break
        if badges:
            acc["names"] += 1
        if sw > 50 and sh > 22 and not has_sprite:
            acc["names"] += 1

    for child in skeleton.get("children") or []:
        expected(child, show_wireframe, show_names, depth + 1, acc)
    return acc


def cli_skeleton(prefab):
    proc = subprocess.run([CLI, "manifest", "--skeleton-only", "--with-index", prefab],
                          capture_output=True, text=True, encoding="utf-8", errors="replace")
    return json.loads(proc.stdout)["layers"][0]


def gui_stats(prefab, show_wireframe, show_names):
    args = [GUI, "--selftest", prefab, "--no-state"]
    if show_wireframe:
        args.append("--wireframe")
    if show_names:
        args.append("--names")
    out = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                         errors="replace").stdout
    line = [l for l in out.splitlines() if l.startswith("overlay ")]
    if not line:
        raise AssertionError("GUI 未输出 overlay 行：\n" + out)
    return dict(kv.split("=", 1) for kv in line[0].split() if "=" in kv)


def main():
    prefabs = sys.argv[1:] or DEFAULT_PREFABS
    failed = 0
    for prefab in prefabs:
        sk = cli_skeleton(prefab)
        for wire, names in ((True, False), (True, True), (False, True)):
            exp = expected(sk, wire, names)
            got = gui_stats(prefab, wire, names)
            ok = (int(got["outline"]) == exp["outline"]
                  and int(got["names"]) == exp["names"]
                  and int(got["fills"]) == exp["fills"])
            print("%s %-52s wire=%d names=%d  expect o/n/f=%d/%d/%d  gui=%s/%s/%s"
                  % ("OK  " if ok else "FAIL", os.path.basename(prefab), wire, names,
                     exp["outline"], exp["names"], exp["fills"],
                     got["outline"], got["names"], got["fills"]))
            if not ok:
                failed += 1
    print("\n[%s] 叠加选取逻辑对拍：%d 个 prefab × 3 种开关，失败 %d"
          % ("OK" if failed == 0 else "FAILED", len(prefabs), failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())