"""AI tool latency and freshness regressions; no model account or network required."""
import argparse
import base64
import io
import json
import os
from pathlib import Path

from PIL import Image

import gui_ai_panel as ai
import gui_workspace_tabs as tabs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ai.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ai.OUT = ai.ROOT / "tests/out/gui_ai_performance"
    ai.PREFABS = ai.OUT / "project/assets/Prefab"
    ai.WORKING, ai.OTHER = ai.PREFABS / "Working.prefab", ai.PREFABS / "Other.prefab"
    tabs.OUT, tabs.reset_files = ai.OUT, ai.reset_files
    ai.OUT.mkdir(parents=True, exist_ok=True)
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    os.environ["PREFAB_PREVIEW_NODE_CLIPBOARD_FILE"] = str(ai.OUT / "clipboard.json")
    os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(ai.OUT / "bridge")

    def run(name, actions, frames=48):
        return tabs.run(args.exe, name, actions, frames=frames, root=ai.PREFABS, source=ai.WORKING)

    def calls(report):
        return [e for e in report["events"] if e["op"] == "ai-test-call" and "result" in e]

    def png(result):
        return base64.b64decode(result["data"]["content"][0]["data"], validate=True)

    # Back-to-back requests share a frame; a document revision must invalidate it.
    report = run("screenshot_cache", [ai.action(3, "ai-test-begin"),
        ai.call(6, "capture_screenshot"), ai.call(6, "capture_screenshot"),
        ai.edit(10, "DIFFERENT PIXELS"), ai.call(10, "capture_screenshot"), ai.call(10, "capture_screenshot")])
    results = calls(report)
    assert png(results[0]["result"]) == png(results[1]["result"])
    assert png(results[3]["result"]) == png(results[4]["result"]) != png(results[0]["result"])
    perf = report["ai"]["performance"]
    assert perf["cacheHits"] == 2 and perf["toolCalls"] == 5, perf
    assert perf["cacheBytes"] <= 16 * 1024 * 1024
    assert all(row["responseBytes"] > 0 and row["editorMs"] >= 0 for row in perf["tools"])
    assert perf["localPhases"]["imageEncodingMs"] > 0 and "readbackMs" in perf["localPhases"]

    # Preview options change pixels without changing the document revision.
    freshness = run("preview_freshness", [ai.action(3, "ai-test-begin"), ai.call(6, "capture_screenshot"),
        ai.action(10, "ai-test-redraw", noText=True),
        ai.call(14, "capture_screenshot"), ai.call(14, "capture_screenshot")])
    fresh_calls = calls(freshness)
    assert png(fresh_calls[0]["result"]) != png(fresh_calls[1]["result"])
    assert fresh_calls[0]["result"]["revision"] == fresh_calls[1]["result"]["revision"]
    assert freshness["ai"]["performance"]["cacheHits"] == 1

    obj = {"id": -2, "token": (1 << 52) | 2}
    region = {"x": 420, "y": 260, "width": 840, "height": 500}
    visual = run("reference_cache_and_metadata", [
        ai.action(3, "drop-files", target="preview-view", paths=[str(ai.OUT / "AI 大参考图.png")]),
        ai.action(10, "ai-test-begin"),
        ai.call(14, "inspect_node_visual", object=obj), ai.call(14, "inspect_node_visual", object=obj),
        ai.call(18, "inspect_node_visual", object=obj, includeImage=False),
        ai.call(22, "inspect_node_visual", object=obj, region=region),
        ai.call(22, "inspect_node_visual", object=obj, region=region),
        ai.call(26, "inspect_node_visual", object=obj, includeImage="false")])
    vc = calls(visual)
    assert png(vc[0]["result"]) == png(vc[1]["result"])
    meta = vc[2]["result"]["data"]
    assert "content" not in meta and meta["source"]["mode"] == "metadataOnly"
    assert meta["source"]["colors"] == vc[0]["result"]["data"]["source"]["colors"]
    colors = Image.open(ai.OUT / "AI 大参考图.png").convert("RGBA").getcolors(10000)
    dominant = min(colors, key=lambda pair: (-pair[0], pair[1][:3]))[1][:3]
    assert tuple(meta["source"]["colors"]["dominant"]["rgb"]) == dominant
    actual = Image.open(io.BytesIO(png(vc[3]["result"]))).convert("RGBA")
    expected = Image.open(ai.OUT / "AI 大参考图.png").convert("RGBA").crop((420, 260, 1260, 760))
    assert actual.size == expected.size and actual.tobytes() == expected.tobytes()
    assert png(vc[3]["result"]) == png(vc[4]["result"])
    assert vc[5]["result"]["error"]["code"] == "invalid_arguments"
    assert visual["ai"]["performance"]["cacheHits"] == 2
    assert visual["ai"]["performance"]["tools"][2]["imageCount"] == 0

    # Exercise the production asynchronous dispatcher with real callbacks. Search
    # waits locally; repeated opens before the queue is processed create one page.
    query = ai.call(6, "search_resources", query="Other", type="cc.Prefab")
    query.update(bridge=True, label="search")
    wait = ai.call(40, "wait_document", requestId="open:" + ai.workspace_key(ai.OTHER))
    wait.update(bridge=True, label="page")
    background = run("local_search_and_page_wait", [ai.action(3, "ai-test-begin"),
        ai.action(4, "ai-test-resource-delay", ms=300), query,
        ai.action(10, "wait", ms=200), ai.action(18, "wait", ms=200),
        ai.action(28, "ai-test-take-result", label="search"),
        ai.call(38, "open_document", path=str(ai.OTHER)), ai.call(38, "open_document", path=str(ai.OTHER)), wait,
        ai.action(48, "wait", ms=200), ai.action(58, "wait", ms=200),
        ai.action(68, "ai-test-take-result", label="page"), ai.call(72, "get_context", documentId=ai.workspace_key(ai.OTHER)),
        ai.action(80, "ai-test-complete")], frames=94)
    taken = [e for e in background["events"] if e["op"] == "ai-test-take-result"]
    assert all(e["ready"] and not e["result"]["isError"] for e in taken), taken
    page = json.loads(taken[1]["result"]["content"][-1]["text"])
    assert page["ready"] and not page["loading"]
    assert calls(background)[-1]["result"]["documentId"] == ai.workspace_key(ai.OTHER)
    assert background["activeWorkspace"] == 1 and len(tabs.pages(background)) == 1
    bp = background["ai"]["performance"]
    assert bp["toolCalls"] == 5, bp
    assert len([r for r in bp["tools"] if r["tool"] == "prefab_wait_document"]) == 1
    search_metric = next(row for row in bp["tools"] if row["tool"] == "prefab_search_resources")
    assert 2 <= search_metric["attempts"] < 30 and search_metric["waitPolls"] > 0
    assert bp["session"]["totalMs"] >= bp["session"]["editorMs"]
    assert bp["session"]["workspaceLoads"], bp
    assert any("[AI耗时]" in line for line in background["log"])

    cancel_query = ai.call(6, "search_resources", query="Other", type="cc.Prefab")
    cancel_query.update(bridge=True, label="cancel")
    cancelled = run("cancel_pending_search", [ai.action(3, "ai-test-begin"),
        ai.action(4, "ai-test-resource-delay", ms=5000), cancel_query,
        ai.action(10, "ai-stop"), ai.action(16, "ai-test-take-result", label="cancel")])
    cancelled_result = next(e for e in cancelled["events"] if e["op"] == "ai-test-take-result")
    assert cancelled_result["ready"] and cancelled_result["result"]["isError"]
    assert not cancelled["ai"]["busy"]

    summary = {"screenshotMs": [e["toolMs"] for e in results if e["result"].get("data", {}).get("content")],
               "referenceMs": [e["toolMs"] for e in vc[:5]], "localWait": bp}
    (ai.OUT / "performance.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps({k: v for k, v in summary.items() if k != "localWait"}))
    print("PASS AI cache freshness, native pixels, metadata, local waits and performance counters")


if __name__ == "__main__":
    main()
