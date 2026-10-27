"""Render-log transitions through real GUI opens, edits, animation and async loading."""
import argparse
import json
import os
from pathlib import Path
import subprocess

from gui_ai_commands import action, command, values
from gui_inspector_edit import node, ref
from gui_workspace_loading import state_for

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_preview_logging"
PREFABS = OUT / "project/assets/Prefab"
SOURCE = PREFABS / "正常.prefab"
OTHER = PREFABS / "缺失.prefab"
CLIP = "60000000-0000-4000-8000-000000000001"


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")


def fixture(missing=False):
    data = [{"__type__": "cc.Prefab", "data": ref(1)},
            node("Root", children=(2, 3, 4), components=(7,)),
            node("A", parent=1, components=(5,)), node("B", parent=1, components=(6,)),
            node("Unrelated", parent=1),
            {"__type__": "cc.Sprite", "node": ref(2), "_enabled": missing,
             "_spriteFrame": {"__uuid__": "missing-a"}, "_sizeMode": 0},
            {"__type__": "cc.Sprite", "node": ref(3), "_enabled": False,
             "_spriteFrame": {"__uuid__": "missing-b"}, "_sizeMode": 0},
            {"__type__": "cc.Animation", "node": ref(1), "_enabled": True,
             "_clips": [{"__uuid__": CLIP}], "_defaultClip": {"__uuid__": CLIP}, "playOnLoad": False}]
    for i in (2, 3, 4):
        data[i]["_contentSize"] = {"width": 40, "height": 40}
        data[i]["_trs"]["array"][0] = (i - 3) * 120
    return data


def edit(frame, *changes):
    return command(frame, "property.apply", {"operations": [
        {"op": "set_property", "object": {"id": obj}, "path": path, "value": value}
        for obj, path, value in changes]})


def redraw(frame):
    return action(frame, "ai-test-redraw")


def preview_lines(report):
    return [line for line in report["log"] if line.startswith("渲染 ") or
            line.startswith("[警告] 缺失精灵帧") or line.startswith("精灵帧缺失已恢复")]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    write(SOURCE, fixture())
    write(OTHER, fixture(True))
    animation = PREFABS.parent / "Animation/Test.anim"
    # Animation temporarily hides a missing sprite: it must not consume the recovery baseline.
    write(animation, {"__type__": "cc.AnimationClip", "_name": "Test", "_duration": 1,
        "sample": 60, "speed": 1, "wrapMode": 1, "events": [], "curveData": {"paths": {
            "A": {"props": {"active": [{"frame": 0, "value": False}, {"frame": 1, "value": False}]}}}}})
    write(animation.with_suffix(".anim.meta"), {"uuid": CLIP, "importer": "animation-clip"})
    environment = os.environ.copy()
    environment.update(PREFAB_AI_DISABLE_DISCOVERY="1", PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR=str(OUT / "bridge"),
                       PREFAB_PREVIEW_NODE_CLIPBOARD_FILE=str(OUT / "clipboard.json"))

    def run(name, renderer, actions, source=SOURCE, restored=False):
        name = renderer + "_" + name
        script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
        actions = [action(3, "hover", target="tab:1"), action(4, "ai-test-begin")] + actions
        write(script, actions)
        report.unlink(missing_ok=True)
        original = {p: p.read_bytes() for p in (SOURCE, OTHER)}
        opening = ["--no-state", "--prefab-root", str(PREFABS), "--open", str(source), "--inspect-node", "1"]
        if restored:
            state = OUT / (name + "_state.json")
            write(state, state_for(PREFABS, [source]))
            opening = ["--state-file", str(state)]
        p = subprocess.run([str(args.exe.resolve()), "--no-auto-index", "--ui-scale", "1",
            "--preview-renderer", renderer, *opening, "--shot", str(OUT / (name + ".png")),
            "--shot-frames", str(max(a["frame"] for a in actions) + 6), "--edit-script", str(script),
            "--edit-report", str(report)], cwd=ROOT, env=environment, capture_output=True, timeout=90)
        assert p.returncode == 0 and report.exists(), (name, p.stdout, p.stderr)
        result = json.loads(report.read_text(encoding="utf-8"))
        assert not [e for e in result["events"] if e.get("error")], (name, result["events"])
        assert all(v.get("ok") for v in values(result)), (name, values(result))
        assert all(path.read_bytes() == content for path, content in original.items()), name
        lines = preview_lines(result)
        assert all("缺失精灵帧 0" not in line for line in result["log"]), (name, result["log"])
        print("PASS", name, flush=True)
        return lines, result

    for renderer in ("gpu", "cpu"):
        lines, _ = run("normal_redraw", renderer, [redraw(7), edit(10, (4, "/@position/y", 30)), redraw(14)])
        assert len(lines) == 1 and " ms ：" in lines[0] and lines[0].endswith(SOURCE.name), lines

        lines, _ = run("reopen_and_switch", renderer, [redraw(7), action(10, "open", path=str(SOURCE)),
            action(16, "open", path=str(OTHER)), redraw(20), action(24, "open", path=str(SOURCE))])
        assert len(lines) == 4 and all(line.startswith("渲染 ") for line in lines), lines
        assert "缺失精灵帧 1" in lines[2] and "缺失精灵帧" not in lines[3], lines

        lines, _ = run("missing_transitions", renderer, [
            edit(7, (5, "/_enabled", True)), redraw(10), edit(13, (4, "/@position/y", 30)),
            edit(17, (5, "/_enabled", False), (6, "/_enabled", True)), redraw(20),
            edit(23, (5, "/_enabled", True)), edit(27, (5, "/_enabled", False), (6, "/_enabled", False)),
            redraw(30), edit(33, (5, "/_enabled", True))])
        assert len(lines) == 6, lines
        assert [line.split("：")[0] for line in lines[1:]] == [
            "[警告] 缺失精灵帧 1", "[警告] 缺失精灵帧 1", "[警告] 缺失精灵帧 2",
            "精灵帧缺失已恢复", "[警告] 缺失精灵帧 1"], lines

        lines, _ = run("missing_initial", renderer, [redraw(7), edit(10, (4, "/@position/y", 30)), redraw(14)], source=OTHER)
        assert len(lines) == 1 and "缺失精灵帧 1" in lines[0], lines

        lines, result = run("animation_silent", renderer, [
            command(7, "animation.control", {"clip": CLIP, "action": "seek", "time": 0.5}),
            redraw(10), action(11, "preview-checkpoint")], source=OTHER)
        assert len(lines) == 1 and "缺失精灵帧 0" in result["status"], (lines, result["status"])

        lines, _ = run("animation_keeps_baseline", renderer, [
            command(7, "animation.control", {"clip": CLIP, "action": "seek", "time": 0.5}), redraw(10),
            edit(14, (5, "/_enabled", False)), redraw(18)], source=OTHER)
        assert len(lines) == 2 and lines[1].startswith("精灵帧缺失已恢复"), lines

        for source in (SOURCE, OTHER):
            lines, _ = run("restored_" + source.stem, renderer,
                [action(6, "wait-workspace-ready", tab=1), redraw(9), redraw(12)], source=source, restored=True)
            assert len(lines) == 1 and lines[0].startswith("渲染 "), lines
            assert ("缺失精灵帧 1" in lines[0]) == (source == OTHER), lines
    print("All preview logging checks passed.")


if __name__ == "__main__":
    main()
