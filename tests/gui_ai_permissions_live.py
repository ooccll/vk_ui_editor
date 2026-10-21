"""Opt-in real CLI reference-image alignment through the production ImGui editor.

Uses the current CLI login/model, edits only isolated in-memory Prefabs, and checks
native image reads, previously omitted tools, completion, undo and redo.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess

from PIL import Image, ImageDraw, ImageFont
from gui_inspector_edit import node, label, ref

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_permissions_live"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--provider", choices=("codex", "kscc", "grok"), default="codex")
    parser.add_argument("--model", default="")
    parser.add_argument("--effort", default="")
    parser.add_argument("--timeout", type=int, default=180)
    args = parser.parse_args()
    out = OUT / args.provider
    prefabs = out / "assets/Prefab"
    prefabs.mkdir(parents=True, exist_ok=True)
    source = prefabs / "PanelGift.prefab"
    other = prefabs / "Other.prefab"
    original = [{"__type__": "cc.Prefab", "data": ref(1)}, node("PanelGift", children=(2,)),
                node("Title", parent=1, components=(3,)), label(2, "赠送礼物")]
    original[1]["_contentSize"].update(width=1600, height=900)
    original[2]["_contentSize"].update(width=320, height=80)
    original[2]["_trs"]["array"][0] = -300
    source.write_text(json.dumps(original, ensure_ascii=False, indent=2), encoding="utf-8")
    other.write_text(json.dumps(original, ensure_ascii=False), encoding="utf-8")
    for index, path in enumerate((source, other), 1):
        path.with_suffix(".prefab.meta").write_text(json.dumps({"importer": "prefab",
            "uuid": f"84000000-0000-4000-8000-{index:012d}"}), encoding="utf-8")
    before = {p: p.read_bytes() for p in (source, other)}
    reference = out / "参考图.png"
    image = Image.new("RGBA", (1600, 900), (24, 30, 48, 255))
    draw = ImageDraw.Draw(image)
    draw.rectangle((1040, 150, 1360, 230), fill=(235, 190, 72, 255))
    font = ImageFont.truetype("C:/Windows/Fonts/msyh.ttc", 40)
    draw.text((1200, 190), "赠送礼物", font=font, anchor="mm", fill=(20, 24, 32, 255))
    image.save(reference)
    prompt = (
        "把 Title 节点的‘赠送礼物’标题中心与参考图黄色标题框中心对齐，保持文字和大小不变。"
        "这是隔离验收，必须实际调用工具，不能只口头回答："
        "先用 prefab_inspect_node_visual(includeImage=true) 读取参考图原图总览，"
        "再用 region={x:900,y:80,width:600,height:300} 读取原尺寸局部图确认标题框；"
        "另外调用 prefab_capture_node_screenshot 截取参考图节点。"
        "先调用 prefab_list_documents；用 prefab_search_resources(type=cc.Prefab,query=Other)"
        "找到 Other.prefab 的准确 path，再调用 prefab_open_document；使用其 requestId 调用 prefab_wait_document。"
        "Other 只查看，不修改。最后修改当前 PanelGift.prefab 的 Title 节点，"
        "原图坐标左上为(0,0)，布局坐标以父节点中心为原点，Y向上。"
        "只提交一批坐标修改，finishEditing=true。全程只使用编辑器 MCP，不使用本地命令或直接文件操作。"
    )
    def action(frame, op, **kw):
        return {"frame": frame, "op": op, **kw}
    actions = [action(2, "ai-config", provider={"kscc": 0, "codex": 1, "grok": 2}[args.provider],
                      model=args.model, effort=args.effort),
               action(3, "drop-files", target="preview-view", paths=[str(reference)]),
               action(6, "ai-prompt", text=prompt), action(8, "ai-start"),
               action(9, "ai-wait", timeoutMs=args.timeout * 1000),
               action(12, "ai-test-state"), action(14, "undo"), action(16, "ai-test-state"),
               action(18, "redo"), action(20, "ai-test-state")]
    script, report = out / "script.json", out / "report.json"
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    env = dict(os.environ, PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR=str(out / "bridge"),
               PREFAB_PREVIEW_NODE_CLIPBOARD_FILE=str(out / "clipboard.json"))
    process = subprocess.run([str(args.exe), "--no-auto-index", "--no-state", "--prefab-root", str(prefabs),
        "--open", str(source), "--inspect-node", "1", "--shot", str(out / "aligned.png"),
        "--shot-frames", "25", "--edit-script", str(script), "--edit-report", str(report)],
        cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=args.timeout + 45)
    (out / "process.log").write_bytes(process.stdout)
    assert process.returncode == 0, (process.returncode, process.stdout.decode("utf-8", errors="replace"))
    result = json.loads(report.read_text(encoding="utf-8"))
    assert not [e for e in result["events"] if e["error"]], result["events"]
    assert next(e for e in result["events"] if e["op"] == "ai-start")["started"]
    states = [e for e in result["events"] if e["op"] == "ai-test-state"]
    aligned, undone, redone = states
    position = aligned["document"][2]["_trs"]["array"][:3]
    assert abs(position[0] - 400) <= 8 and abs(position[1] - 260) <= 8, position
    assert aligned["dirty"] and not aligned["ai"]["busy"]
    assert undone["document"] == original and not undone["dirty"], "Undo failed"
    assert redone["document"] == aligned["document"] and redone["dirty"], "Redo failed"
    assert all(path.read_bytes() == content for path, content in before.items()), "Source Prefab was written"
    performance = result["ai"]["performance"]
    tools = performance["tools"]
    required = {"prefab_inspect_node_visual", "prefab_capture_node_screenshot",
                "prefab_list_documents", "prefab_open_document", "prefab_wait_document"}
    assert required <= {row["tool"] for row in tools if row.get("ok")}, tools
    assert sum(row.get("imageCount", 0) for row in tools) >= 3, "Original/crop/screenshot pixels were not returned"
    messages = [m for items in result["ai"]["histories"].values() for m in items]
    assert not [m for m in messages if m["role"] == "错误"], messages
    print("PASS LIVE", args.provider, "position=", position, "images=", sum(r.get("imageCount", 0) for r in tools),
          "undo=true redo=true sourceUnchanged=true")


if __name__ == "__main__":
    main()
