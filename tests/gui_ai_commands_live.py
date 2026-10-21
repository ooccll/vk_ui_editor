"""Real CLI discovery and cross-Prefab command acceptance; isolated, unsaved files."""
import argparse
import json
import os
from pathlib import Path
import subprocess
from gui_inspector_edit import node, label, ref

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--provider", choices=("kscc", "codex", "grok"), required=True)
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--timeout", type=int, default=180)
    args = parser.parse_args()
    out = ROOT / "tests/out/gui_ai_commands_live" / args.provider
    prefabs = out / "assets/Prefab"
    prefabs.mkdir(parents=True, exist_ok=True)
    working, other = prefabs / "Working.prefab", prefabs / "Other.prefab"
    original = [{"__type__": "cc.Prefab", "data": ref(1)}, node("Working", children=(2,)), node("TargetParent", parent=1)]
    source = [{"__type__": "cc.Prefab", "data": ref(1)}, node("Other", children=(2,)),
              node("SourceBranch", parent=1, components=(3,), children=(4,)), label(2, "COPY THIS"), node("Nested", parent=2)]
    source[2]["futureField"] = {"internal": ref(4), "asset": {"__uuid__": "preserved-resource"}}
    for index, (path, data) in enumerate(((working, original), (other, source)), 1):
        path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
        path.with_suffix(".prefab.meta").write_text(json.dumps({"importer": "prefab", "uuid": f"88000000-0000-4000-8000-{index:012d}"}), encoding="utf-8")
    before = {p: p.read_bytes() for p in (working, other)}
    prompt = (
        "这是隔离验收。将 Other.prefab 中的 SourceBranch 节点及完整子树，复制一次到当前 Working.prefab 的 TargetParent 节点下。"
        "必须使用工具完成实际编辑：先 prefab_get_capabilities 查询 node.copy_to 的 schema；搜索并打开 Other.prefab，"
        "读取源和目标文档的 revision、节点 id/token，然后用 prefab_execute_command(command=node.copy_to) 一次完成复制，禁止手动重建子树。"
        "源预制保持不变，不保存任何预制。完成检查后调用 prefab_finish_task 结束整个任务。只使用编辑器 MCP，不使用本地命令。"
    )
    def action(frame, op, **kw):
        return dict(frame=frame, op=op, **kw)
    actions = [action(2, "ai-config", provider={"kscc": 0, "codex": 1, "grok": 2}[args.provider]),
               action(3, "ai-prompt", text=prompt), action(5, "ai-start"),
               action(6, "ai-wait", timeoutMs=args.timeout * 1000), action(9, "ai-test-state"),
               action(12, "undo"), action(15, "ai-test-state"), action(18, "redo"), action(21, "ai-test-state")]
    script, report = out / "script.json", out / "report.json"
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    env = dict(os.environ, PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR=str(out / "bridge"),
               PREFAB_PREVIEW_NODE_CLIPBOARD_FILE=str(out / "clipboard.json"))
    process = subprocess.run([str(args.exe), "--no-auto-index", "--no-state", "--prefab-root", str(prefabs),
        "--open", str(working), "--inspect-node", "1", "--shot", str(out / "result.png"), "--shot-frames", "26",
        "--edit-script", str(script), "--edit-report", str(report)], cwd=ROOT, env=env,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=args.timeout + 45)
    (out / "process.log").write_bytes(process.stdout)
    assert process.returncode == 0, (process.returncode, process.stdout.decode("utf-8", errors="replace"))
    result = json.loads(report.read_text(encoding="utf-8"))
    errors = [e for e in result["events"] if e["error"]]
    assert not errors, errors
    states = [e for e in result["events"] if e["op"] == "ai-test-state"]
    copied, undone, redone = states
    children = copied["document"][2]["_children"]
    assert len(children) == 1, copied["document"]
    root = children[0]["__id__"]
    branch = copied["document"][root]
    assert branch["_name"] == "SourceBranch"
    nested = branch["_children"][0]["__id__"]
    assert branch["futureField"]["internal"] == ref(nested)
    assert branch["futureField"]["asset"] == {"__uuid__": "preserved-resource"}
    assert copied["dirty"] and not copied["ai"]["busy"]
    assert undone["document"] == original and not undone["dirty"], "copy was not one undo step"
    assert redone["document"] == copied["document"]
    assert all(p.read_bytes() == content for p, content in before.items())
    tools = result["ai"]["performance"]["tools"]
    required = {"prefab_get_capabilities", "prefab_execute_command", "prefab_finish_task"}
    assert required <= {r["tool"] for r in tools if r.get("ok")}, tools
    print("PASS LIVE", args.provider, "capabilities=true copySubtree=true undo=true redo=true sourceUnchanged=true", flush=True)


if __name__ == "__main__":
    main()
