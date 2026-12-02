"""lua_parity.py — C++ lua 子命令 vs Python lua_analyzer.py 对拍。

两部分：
  1. 单测用例复刻：把 test_lua_analyzer.py 的 Lua 片段（含 call_contexts 传播）写成
     临时文件，逐字段比较 widgets / child_calls。
  2. 真实语料扫描：对 client/mui/Lua 下的一批 .lua 文件（无上下文）做全字段比较。

判定：widgets 与 child_calls 均为**有序**列表，逐条逐字段相等；prefab_args 按位比较。

用法：
  python tests/lua_parity.py --exe prefab_preview_c++.exe ^
      --client-mui G:/HD/sword3-products/client/mui [--limit 600] [--cases-only]
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_PY_TOOL = os.path.abspath(os.path.join(HERE, "..", "..", "prefab_preview"))

# 与 test_lua_analyzer.py 对应的用例（代码 + 可选 contexts + 期望要点）
CASES = [
    {
        "name": "add_prefab_and_prefab_pool",
        "code": """
local View = class("View")
function View:Build()
    UIHelper.AddPrefab(PREFAB_ID.WidgetDirect, self.ScrollViewDirect)
    self.cellPool = PrefabPool.New(PREFAB_ID.WidgetPoolCell)
    self.cellPool:Allocate(self.ScrollViewPool)
end
""",
        "contexts": None,
    },
    {
        "name": "forwarded_prefab_pool_and_parent_stay_paired",
        "code": """\
function View:AllocateRow(pool, parent)
    pool:Allocate(parent)
end
function View:Refresh(pool, parent)
    self:AllocateRow(pool, parent)
end
function View:Build()
    self.poolA = self.poolA or PrefabPool.New(PREFAB_ID.WidgetA)
    local poolB = PrefabPool.New(PREFAB_ID.WidgetB)
    self:Refresh(self.poolA, self.ListA)
    self:Refresh(poolB, self.ListB)
    self:Refresh(poolB, missingParent)
end
""",
        "contexts": None,
        "expected_widgets": [
            ("WidgetA", "ListA", 2, False, "PrefabPool"),
            ("WidgetB", "ListB", 2, False, "PrefabPool"),
        ],
    },
    {
        "name": "forwarded_prefab_pool_uses_assignment_at_call_site",
        "code": """\
function View:AllocateRow(pool, parent)
    pool:Allocate(parent)
end
function View:BuildA()
    self.pool = PrefabPool.New(PREFAB_ID.WidgetA)
    self:AllocateRow(self.pool, self.ListA)
end
function View:BuildB()
    self.pool = PrefabPool.New(PREFAB_ID.WidgetB)
    self:AllocateRow(self.pool, self.ListB)
end
function View:BuildLocal(pool)
    local pool = PrefabPool.New(PREFAB_ID.WidgetLocal)
    pool:Allocate(self.ListLocal)
end
""",
        "contexts": None,
        "expected_widgets": [
            ("WidgetA", "ListA", 2, False, "PrefabPool"),
            ("WidgetB", "ListB", 2, False, "PrefabPool"),
            ("WidgetLocal", "ListLocal", 14, False, "PrefabPool"),
        ],
    },
    {
        "name": "get_bind_script_call_records_prefab_argument",
        "code": """
local View = class("View")
function View:UpdateAward()
    local scriptView = UIHelper.GetBindScript(self.WidgetReward)
    scriptView:OnEnter(tbAwardList, PREFAB_ID.WidgetAwardItem1)
end
""",
        "contexts": None,
    },
    {
        "name": "uiprefab_component_init",
        "code": """
local View = class("View")
function View:UpdateInfo()
    self.tScriptCell = require("Lua/UI/Map/Component/UIPrefabComponent"):CreateInstance()
    self.tScriptCell:Init(self.ScrollViewCampaignContent, PREFAB_ID.WidgetCampaignName)
end
""",
        "contexts": None,
    },
    {
        "name": "context_prefab_pool_and_table_mapping",
        "code": """
local CHOOSEAWARD_PREFAB = {
    [PREFAB_ID.WidgetAwardItem1] = PREFAB_ID.WidgetRewardChooseOneShell,
    [PREFAB_ID.WidgetAward] = PREFAB_ID.WidgetRewardChooseOneShellVertical,
}
local UIQuestAwardComp = class("UIQuestAwardComp")
function UIQuestAwardComp:OnEnter(tbAwardList, WidgetAwardPreFab, bShowCanSelect)
    if WidgetAwardPreFab then
        self:Init(tbAwardList, WidgetAwardPreFab, bShowCanSelect)
        self:UpdateInfo()
    end
end
function UIQuestAwardComp:Init(tbAwardList, WidgetAwardPreFab, bShowCanSelect)
    self.WidgetAwardPreFab = WidgetAwardPreFab
    self.cellAwardPrefab = PrefabPool.New(self.WidgetAwardPreFab)
    self.cellChooseAward = PrefabPool.New(CHOOSEAWARD_PREFAB[self.WidgetAwardPreFab])
end
function UIQuestAwardComp:UpdateInfo()
    self.cellAwardPrefab:Allocate(self.ScrollViewAward)
    if table.get_len(tbCanSelectList) > 0 then
        self.cellChooseAward:Allocate(self.ScrollViewAward)
    end
end
""",
        "contexts": [{"target_var": "WidgetReward", "method_name": "OnEnter",
                      "prefab_args": {"2": ["WidgetAwardItem1"]}, "line_number": 10}],
    },
    {
        "name": "add_prefab_with_subscript_first_arg",
        "code": """
local PageIndex2PrefabID = {
    [1] = PREFAB_ID.WidgetCareerMain,
    [2] = PREFAB_ID.WidgetCareerCollect,
    [3] = PREFAB_ID.WidgetCareerCompete,
}
local UIPanelCareer = class("UIPanelCareer")
function UIPanelCareer:UpdateInfo()
    self.tbScriptPage[self.nSelectedID] = UIHelper.AddPrefab(PageIndex2PrefabID[self.nSelectedID], self.tbWidgetMiddle[self.nSelectedID])
end
""",
        "contexts": None,
    },
    {
        "name": "add_prefab_with_local_parent_conditional",
        "code": """
local View = class("View")
function View:UpdateList(data)
    local parent = data.bIsEnemy and self.ScrollViewHostility or self.ScrollViewFriendly
    local script = UIHelper.AddPrefab(PREFAB_ID.WidgetCombatStatisticsListCell, parent)
end
""",
        "contexts": None,
    },
    {
        "name": "add_prefab_with_local_parent_reassignment",
        "code": """
local View = class("View")
function View:UpdateList()
    local parent = self.ScrollViewY
    UIHelper.AddPrefab(PREFAB_ID.WidgetListItem, parent)
end
""",
        "contexts": None,
    },
    {
        "name": "add_prefab_var_with_self_parent_unchanged",
        "code": """
local View = class("View")
function View:Build()
    local widgetId = PREFAB_ID.WidgetTest
    UIHelper.AddPrefab(widgetId, self.ScrollViewMain)
end
""",
        "contexts": None,
    },
]


def normalize_widgets(widgets):
    return [(w.get("prefab_name"), w.get("parent_var"), int(w.get("line_number") or 0),
             bool(w.get("is_conditional")), w.get("source")) for w in widgets]


def normalize_calls(calls):
    out = []
    for c in calls:
        args = {int(k): list(v) for k, v in (c.get("prefab_args") or {}).items()}
        out.append((c.get("target_var"), c.get("method_name"), int(c.get("line_number") or 0), args))
    return out


def run_cpp(exe, extra):
    proc = subprocess.run([exe, "lua", *extra], capture_output=True, text=True,
                          encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise RuntimeError(f"C++ lua 失败 rc={proc.returncode}: {proc.stderr.strip()}")
    return json.loads(proc.stdout)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=os.path.join(HERE, "..", "prefab_preview_c++.exe"))
    ap.add_argument("--py-tool", default=DEFAULT_PY_TOOL)
    ap.add_argument("--client-mui", required=True)
    ap.add_argument("--limit", type=int, default=600)
    ap.add_argument("--cases-only", action="store_true")
    args = ap.parse_args()

    exe = os.path.abspath(args.exe)
    if not os.path.isfile(exe):
        print(f"找不到可执行文件: {exe}", file=sys.stderr)
        return 2

    sys.path.insert(0, os.path.abspath(args.py_tool))
    import lua_analyzer  # type: ignore

    failures = []
    tmpdir = tempfile.mkdtemp(prefix="lua_parity_")

    # ---- 1) 单测用例 ----
    for case in CASES:
        code_path = os.path.join(tmpdir, case["name"] + ".lua")
        with open(code_path, "w", encoding="utf-8") as f:
            f.write(case["code"])
        py = lua_analyzer.analyze_lua_file_detailed(code_path, call_contexts=None)
        extra = ["--script", code_path]
        if case["contexts"]:
            ctx_path = os.path.join(tmpdir, case["name"] + ".ctx.json")
            with open(ctx_path, "w", encoding="utf-8") as f:
                json.dump(case["contexts"], f, ensure_ascii=False)
            extra += ["--context", ctx_path]
            py = _py_with_context(lua_analyzer, code_path, case["contexts"])
        cpp = run_cpp(exe, extra)
        pw = normalize_widgets([w.__dict__ for w in py.widgets])
        pc = normalize_calls([c.__dict__ for c in py.child_calls])
        cw = normalize_widgets(cpp["widgets"])
        cc = normalize_calls(cpp["child_calls"])
        expected = case.get("expected_widgets")
        if expected is not None and cw != expected:
            failures.append(f"[case:{case['name']}] widgets 与预期不一致\n  expected={expected}\n  cpp={cw}")
        if pw != cw:
            failures.append(f"[case:{case['name']}] widgets 不一致\n  py ={pw}\n  cpp={cw}")
        if pc != cc:
            failures.append(f"[case:{case['name']}] child_calls 不一致\n  py ={pc}\n  cpp={cc}")
    print(f"[cases] 完成 {len(CASES)} 个用例，累计失败 {len(failures)}")

    # ---- 2) 真实语料扫描 ----
    if not args.cases_only:
        lua_dir = os.path.join(args.client_mui, "Lua")
        if not os.path.isdir(lua_dir):
            print(f"找不到 Lua 目录: {lua_dir}", file=sys.stderr)
            return 2
        cpp = run_cpp(exe, ["--dir", lua_dir, "--limit", str(args.limit)])
        results = cpp["results"]
        print(f"[corpus] C++ 扫描 {len(results)} 个文件（limit={args.limit}）")
        n_widgets = n_calls = 0
        for entry in results:
            rel = entry["script"]
            abs_path = os.path.join(lua_dir, rel.replace("/", os.sep))
            try:
                py = lua_analyzer.analyze_lua_file_detailed(abs_path)
            except Exception as exc:  # noqa: BLE001
                failures.append(f"[corpus] {rel} Python 异常: {exc}")
                continue
            pw = normalize_widgets([w.__dict__ for w in py.widgets])
            pc = normalize_calls([c.__dict__ for c in py.child_calls])
            cw = normalize_widgets(entry["widgets"])
            cc = normalize_calls(entry["child_calls"])
            n_widgets += len(cw)
            n_calls += len(cc)
            if pw != cw:
                failures.append(f"[corpus] {rel} widgets 不一致（py={len(pw)} cpp={len(cw)}）"
                                f"\n  首个差异: {_first_diff(pw, cw)}")
            if pc != cc:
                failures.append(f"[corpus] {rel} child_calls 不一致（py={len(pc)} cpp={len(cc)}）"
                                f"\n  首个差异: {_first_diff(pc, cc)}")
        print(f"[corpus] 共 {n_widgets} 个动态控件、{n_calls} 个子调用，累计失败 {len(failures)}")

    if failures:
        print(f"\n===== lua 对拍失败 {len(failures)} 项 =====")
        for line in failures[:40]:
            print(line)
        if len(failures) > 40:
            print(f"... 其余 {len(failures) - 40} 项省略")
        return 1
    print("\n[OK] lua_analyzer 对拍一致（用例 + 语料 widgets/child_calls）")
    return 0


def _py_with_context(lua_analyzer, code_path, contexts):
    calls = [lua_analyzer.LuaScriptCall(
        target_var=c["target_var"], method_name=c["method_name"],
        prefab_args={int(k): list(v) for k, v in c["prefab_args"].items()},
        line_number=c.get("line_number", 0)) for c in contexts]
    return lua_analyzer.analyze_lua_file_detailed(code_path, call_contexts=calls)


def _first_diff(a, b):
    for i in range(max(len(a), len(b))):
        x = a[i] if i < len(a) else None
        y = b[i] if i < len(b) else None
        if x != y:
            return f"#{i} py={x} cpp={y}"
    return "none"


if __name__ == "__main__":
    raise SystemExit(main())
