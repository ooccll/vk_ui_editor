#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""GUI（ImGui 前端）结构/功能关键词过滤 与 「独立 Python 实现」的对拍。

口径来源：gui.py 的 STRUCTURE_FILTER_RULES / FUNCTION_FILTER_RULES /
_item_matches_keyword_filters / _compose_search_query / _result_type_priority。
本脚本用 Python 侧 search_index 复算「应有结果」，再与 GUI 自检输出（--search /
--struct-kw / --func-kw）比对 mode、条数与前 3 条名称。

注意：Windows 下命令行 argv 按 ANSI 代码页解释，中文参数会乱码，故本脚本把中文取值
写进 UTF-8 临时文件，用 `@文件` 形式传给 GUI（GUI 侧支持 `@file` 读参数）。

用法：
    python tests/gui_kwfilter_parity.py
"""
import io
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)                      # prefab_preview_c++
PY_TOOL = os.path.abspath(os.path.join(ROOT, "..", "prefab_preview"))
sys.path.insert(0, PY_TOOL)
import search_index  # noqa: E402

INDEX = os.path.join(PY_TOOL, "prefab_search_index.json")
GUI = os.path.join(ROOT, "gui_imgui", "build", "vk_ui_editor_debug.exe")
PREFAB = "G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab/Bag/PanelBag.prefab"
# 临时参数文件放 ASCII 路径：`@文件` 的路径本身也走 argv，若含中文同样会被 ANSI 代码页破坏
TMP = "C:/tmp/prefab_gui_kwfilter"
DEFAULT_ROOT = "G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab"

# 结构/功能过滤规则：照抄 gui.py（独立实现，用于交叉验证 C++ 侧移植）
STRUCT = {
    "全屏": {"tags": {"fullscreen"}},
    "弹窗": {"tags": {"popup"}},
    "左侧": {"tags": {"left_side"}},
    "右侧": {"tags": {"right_side"}},
    "中部内容": {"tags": {"middle_content"}},
    "底部导航": {"tags": {"bottom_nav"}},
    "页签": {"tags": {"tab"}},
    "列表": {"tags": {"list"}},
    "表格视图": {"tags": {"tableview"}},
    "滚动区": {"tags": {"scrollview"}},
    "蒙版/遮罩": {"tags": {"mask"}},
    "单选切换": {"tags": {"toggle"}},
    "输入框": {"types": {"editbox"}, "tags": {"editbox", "input"}},
    "树状": {"tags": {"tree"}},
    "进度": {"types": {"progressbar"}, "tags": {"progress"}},
    "滑动条": {"types": {"slider"}, "tags": {"slider"}},
    "翻页": {"tags": {"pageview"}},
}
FUNC = {
    "按钮": {"types": {"button"}, "tags": {"button"}, "tokens": {"btn", "button"}},
    "奖励": {"tags": {"reward"}, "tokens": {"reward", "award"}},
    "帮助": {"tags": {"help"}, "tokens": {"help", "rule", "statement"}},
    "货币": {"tags": {"currency"}, "tokens": {"currency", "coin", "money"}},
    "头像": {"tags": {"head"}, "tokens": {"head", "portrait"}},
    "下载": {"tags": {"download"}, "tokens": {"download"}},
    "背包": {"tags": {"bag"}, "tokens": {"bag"}},
    "确认": {"tags": {"confirmation"}, "tokens": {"confirm", "confirmation"}},
}


def matches(item, rules):
    """"对应 gui.py._item_matches_keyword_filters：规则间「与」，规则内 types/tags/tokens「或」。"""
    if not rules:
        return True
    item_tags = set(item.get("tags") or [])
    item_tokens = set(item.get("tokens") or [])
    item_type = str(item.get("type") or "").lower()
    ui_blob = " ".join(item.get("ui_texts") or []).lower()
    for rule in rules:
        matched = False
        if rule.get("types") and item_type in rule["types"]:
            matched = True
        if not matched and rule.get("tags"):
            if any(search_index.item_matches_effective_tag(item, t) for t in rule["tags"]):
                matched = True
        if not matched and rule.get("tokens"):
            if item_tokens & rule["tokens"] or any(t in ui_blob for t in rule["tokens"]):
                matched = True
        if not matched:
            return False
    return True


def type_priority(item):
    """对应 gui.py._result_type_priority。"""
    t = str(item.get("prefab_kind", item.get("type", "")) or "").lower()
    n = str(item.get("name", "") or "").lower()
    if t == "panel" or n.startswith("panel"):
        return 0
    if "widget" in t or n.startswith("widget"):
        return 1
    return 2


def expect(query, skw, fkw):
    # 对应 gui.py._compose_search_query：文本 + 已选关键词值，空格连接后再检索
    composed = " ".join([p for p in [query, skw, fkw] if p]).strip()
    idx = search_index.load_search_index(INDEX)
    sprite = search_index.search_prefabs_by_sprite_name(composed, index_data=idx)
    if sprite:
        # 精灵名命中即用，且不套用关键词过滤（同原版 apply_keyword_filter=False）
        return "sprite", [i["name"] for i in sprite]
    # GUI 不限制结果数量；Python 的 limit=0 会返回空列表，按索引总条数取全量。
    hits = search_index.search_prefabs(composed, index_data=idx, limit=len(idx.get("items", [])))
    rules = []
    if skw:
        rules.append(STRUCT[skw])
    if fkw:
        rules.append(FUNC[fkw])
    kept = [i for i in hits if matches(i, rules)]
    kept.sort(key=lambda i: (-float(i.get("score_float", i.get("score", 0)) or 0.0),
                             type_priority(i), str(i.get("rel_path", "") or "")))
    return "query", [i["name"] for i in kept]


def write_arg(name, text):
    fp = os.path.join(TMP, name)
    io.open(fp, "w", encoding="utf-8", newline="\n").write(text)
    return "@" + fp


def gui(query, skw, fkw):
    if not os.path.isdir(TMP):
        os.makedirs(TMP, exist_ok=True)
    args = [GUI, "--selftest", PREFAB, "--search", write_arg("kw_q.txt", query),
            "--no-state", "--prefab-root", DEFAULT_ROOT, "--index", INDEX]
    if skw:
        args += ["--struct-kw", write_arg("kw_s.txt", skw)]
    if fkw:
        args += ["--func-kw", write_arg("kw_f.txt", fkw)]
    out = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                         errors="replace").stdout
    head_line = [l for l in out.splitlines() if l.startswith("search ")]
    if not head_line:
        raise AssertionError("GUI 未输出 search 行：\n" + out)
    head = dict(kv.split("=", 1) for kv in head_line[0].split() if "=" in kv)
    names = []
    for line in out.splitlines():
        stripped = line.strip()
        if stripped.startswith("[") and "]" in stripped:
            names.append(stripped.split("]", 1)[1].strip().split()[0])
    return head["mode"], int(head["count"]), names


CASES = [
    ("button", "弹窗", None),
    ("button", None, "按钮"),
    ("button", "弹窗", "按钮"),
    ("panel", "左侧", None),
    ("currency", None, "货币"),
    ("bag", "弹窗", None),      # 精灵名模式：过滤不生效
    ("reward", "弹窗", None),
    ("button", None, None),
]


def main():
    failed = 0
    for query, skw, fkw in CASES:
        exp_mode, exp_names = expect(query, skw, fkw)
        gui_mode, gui_count, gui_names = gui(query, skw, fkw)
        ok = (exp_mode == gui_mode and len(exp_names) == gui_count
              and exp_names[:3] == gui_names[:3])
        status = "OK  " if ok else "FAIL"
        print("%s q=%-9s struct=%-6s func=%-5s expect %s/%d %s | gui %s/%d %s"
              % (status, query, skw or "-", fkw or "-", exp_mode, len(exp_names),
                 exp_names[:3], gui_mode, gui_count, gui_names[:3]))
        if not ok:
            failed += 1
    print("\n[%s] 关键词过滤对拍：%d 个用例，失败 %d"
          % ("OK" if failed == 0 else "FAILED", len(CASES), failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
