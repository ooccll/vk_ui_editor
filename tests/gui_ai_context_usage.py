"""Context ring, native hover tooltip and per-conversation usage in real ImGui."""
import argparse
import json
import os
from pathlib import Path
from PIL import Image

import gui_ai_panel as panel
import gui_workspace_tabs as tabs

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_ai_context_usage"
action = panel.action


def states(report):
    return [e for e in report["events"] if e["op"] == "ai-test-state"]


def usage(state):
    return state["ai"]["contextUsage"][state["currentConversation"]]


def check_ring_contrast(path, rect):
    image = Image.open(path).convert("RGB")
    left, top, right, bottom = map(round, rect)
    def luminance(rgb):
        linear = [(v / 255 / 12.92 if v / 255 <= .04045 else ((v / 255 + .055) / 1.055) ** 2.4) for v in rgb]
        return sum(v * weight for v, weight in zip(linear, (.2126, .7152, .0722)))
    background = luminance(image.getpixel(((left + right) // 2, (top + bottom) // 2)))
    ring = max(luminance(image.getpixel((x, y))) for x in range(left, right) for y in range(top, bottom))
    assert (ring + .05) / (background + .05) >= 3, (ring, background)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    os.environ["PREFAB_AI_DISABLE_DISCOVERY"] = "1"
    panel.PREFABS = OUT / "中文上下文工程/assets/Prefab"
    panel.WORKING = panel.PREFABS / "Working.prefab"
    panel.OTHER = panel.PREFABS / "Other.prefab"
    panel.OUT = OUT
    tabs.OUT = OUT
    tabs.reset_files = panel.reset_files

    def run(name, actions=(), **kwargs):
        result = tabs.run(args.exe, name, actions, frames=kwargs.pop("frames", 32),
                          root=panel.PREFABS, source=panel.WORKING, **kwargs)
        assert json.loads(panel.WORKING.read_text(encoding="utf-8")) == panel.fixture(), name
        return result

    unknown = run("unknown", [action(2, "ai-config"), action(6, "hover", target="ai-context-usage"),
                             action(10, "ai-test-state")])
    assert "ai-context-usage-tooltip" in unknown["controls"]
    check_ring_contrast(OUT / "unknown.png", unknown["controls"]["ai-context-usage"])
    u = states(unknown)[0]
    assert usage(u)["used"] is None and usage(u)["capacity"] is None
    assert "暂未提供上下文用量" in u["contextUsageTooltip"] and "0.0%" not in u["contextUsageTooltip"]

    sample = {"used": 32000, "capacity": 128000, "model": "reported-model"}
    for provider, label in enumerate(("kscc", "Codex", "Grok")):
        known = run("known_" + label, [action(2, "ai-config", provider=provider),
            action(4, "ai-test-usage", usage=sample), action(6, "hover", target="ai-context-usage"),
            action(10, "ai-test-state"), action(12, "ai-config", model="pending-model"), action(16, "ai-test-state")])
        assert "ai-context-usage-tooltip" in known["controls"]
        tip = states(known)[-1]["contextUsageTooltip"]
        assert label in tip and "reported-model" in tip and "pending-model" not in tip
        assert "25.0%" in tip and "32,000 / 128,000 tokens" in tip
        assert "96,000" not in tip and "\n剩余 " not in tip
        assert "数据来源" not in tip and "上报" not in tip

    partial = run("partial", [action(2, "ai-config"),
        action(4, "ai-test-usage", usage={"used": 32000, "model": "partial-model"}),
        action(6, "hover", target="ai-context-usage"), action(10, "ai-test-state")])
    assert "ai-context-usage-tooltip" in partial["controls"]
    tip = states(partial)[0]["contextUsageTooltip"]
    assert "32,000" in tip and "总容量暂未提供" in tip and "%" not in tip

    lifecycle = run("lifecycle", [action(2, "ai-config"), action(4, "ai-test-usage", usage=sample),
        action(6, "ai-test-begin"), action(8, "ai-test-state"),
        action(10, "ai-test-usage", usage={**sample, "used": 8000}),
        action(12, "ai-test-usage", usage={**sample, "used": 99999}, turnId="stale-turn"),
        action(14, "ai-test-state"), action(16, "ai-test-complete", success=False),
        action(18, "ai-test-state"), action(20, "ai-new-chat"), action(22, "ai-test-state")])
    snapshots = states(lifecycle)
    assert snapshots[0]["ai"]["busy"] and usage(snapshots[0])["used"] == 32000
    assert usage(snapshots[1])["used"] == 8000 and usage(snapshots[2])["used"] == 8000
    assert not snapshots[2]["ai"]["busy"] and usage(snapshots[3])["used"] is None
    old_key = snapshots[0]["currentConversation"]
    assert snapshots[3]["ai"]["contextUsage"][old_key]["used"] == 8000

    stopped = run("stopped", [action(2, "ai-config"), action(4, "ai-test-begin"),
        action(6, "ai-test-usage", usage=sample), action(8, "hover", target="ai-context-usage"),
        action(10, "ai-test-state"), action(12, "ai-stop"), action(16, "ai-test-state")])
    assert states(stopped)[0]["ai"]["busy"] and usage(states(stopped)[-1])["used"] == 32000
    assert "ai-send" in stopped["controls"] and "ai-context-usage-tooltip" in stopped["controls"]

    for scale in (1, 1.5, 2):
        for width in (160, 560):
            sized = run(f"layout_{scale}_{width}", [action(2, "ai-config"),
                action(3, "list-panel", width=width * scale), action(4, "ai-test-usage", usage=sample),
                action(6, "hover", target="ai-context-usage")], scale=scale)
            c = sized["controls"]
            assert "ai-context-usage-tooltip" in c
            panel_rect = c["list-panel"]
            for name in ("ai-plus", "ai-model", "ai-context-usage", "ai-send"):
                r = c[name]
                assert panel_rect[0] <= r[0] < r[2] <= panel_rect[2] + 1, (scale, width, name, r)
                assert panel_rect[1] <= r[1] < r[3] <= panel_rect[3] + 1, (scale, width, name, r)
            ring, send = c["ai-context-usage"], c["ai-send"]
            assert ring[2] <= send[0] and abs(ring[1] - send[1]) <= 1
    print("PASS AI context ring, tooltip, lifecycle and scaled layouts", flush=True)


if __name__ == "__main__":
    main()
