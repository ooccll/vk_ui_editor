"""画布命中模式：实际悬停/点击、切换、状态恢复与动态控件回归。"""
import json
import subprocess
from pathlib import Path
from PIL import Image, ImageChops
from gui_hover_pick_parity import flatten
from gui_preview_zoom import click, preview_view

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_hit_modes"
EXE = ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"
SOURCE = Path("G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab/PvP/PvPJJC/PvPJJCReview/PanelPvPJJCReview.prefab")


def run(name, actions=(), prefer=None, extra=(), state=None, restore=False):
    OUT.mkdir(parents=True, exist_ok=True)
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions), encoding="utf-8")
    args = [str(EXE), "--no-auto-index", "--ui-scale", "1", "--shot", str(OUT / (name + ".png")),
            "--shot-frames", "30", "--edit-script", str(script), "--edit-report", str(report)]
    args += ["--state-file", str(state)] if state else ["--no-state"]
    if not restore:
        args += ["--prefab-root", str(SOURCE.parents[3]), "--open", str(SOURCE)]
    if prefer is not None:
        args += ["--preview-state", json.dumps({"prefer_visible_renderable": prefer})]
    proc = subprocess.run(args + list(extra), cwd=ROOT, capture_output=True, timeout=90)
    assert proc.returncode == 0, (name, proc.stdout, proc.stderr)
    r = json.loads(report.read_text(encoding="utf-8"))
    assert not [e for e in r["events"] if e["error"]], (name, r["events"])
    assert not r["dirty"], name
    print("PASS", name, flush=True)
    return r


def point(r, node_name, fy=.5):
    n = next(n for n in flatten(r["skeleton"]) if n["name"] == node_name)
    x, y = (n["_l"] + n["_r"]) / 2, n["_t"] + (n["_b"] - n["_t"]) * fy
    v = preview_view(r)
    return ((v[0] + v[2]) / 2 + r["pan"][0] + (x-r["imageSize"][0]/2)*r["zoom"],
            (v[1] + v[3]) / 2 + r["pan"][1] + (y-r["imageSize"][1]/2)*r["zoom"])


def pointer(xy, frame=5, down=None):
    a = {"frame": frame, "op": "pointer", "x": xy[0], "y": xy[1]}
    if down is not None:
        a["down"] = down
    return a


def main():
    original = SOURCE.read_bytes()
    probe = run("probe", extra=("--hover", "10,10"))
    assert probe["previewState"]["prefer_visible_renderable"] is False
    blank = point(probe, "WidgetPlayerList")
    row = point(probe, "WidgetTogJJCPlayerCell")
    for prefer in (False, True):
        for label, xy, expected_name in [("blank", blank, "WidgetPlayerList"), ("row", row, "WidgetTogJJCPlayerCell")]:
            expected_id = next(i for i, n in enumerate(probe["document"]) if n.get("_name") == expected_name)
            name = f"{label}_{prefer}"
            hover = run(name, [pointer(xy)], prefer, extra=("--hover", f"{xy[0]},{xy[1]}"))
            selected = run(name + "_click", [pointer(xy), pointer(xy, 6, True), pointer(xy, 7, False)], prefer,
                           extra=("--hover", f"{xy[0]},{xy[1]}"))
            if not prefer:
                assert selected["selected"] == expected_id, (label, selected["selected"])
            else:
                assert selected["selected"] != expected_id
            assert selected["document"][selected["selected"]]["_name"] == hover["previewHoverName"]
            assert hover["imageHash"] == selected["imageHash"] == probe["imageHash"]
            # Hover outline is an overlay: actual screenshot changes while image pixels stay identical.
            a, b = Image.open(OUT / (name + ".png")), Image.open(OUT / "probe.png")
            assert ImageChops.difference(a.convert("RGB"), b.convert("RGB")).getbbox()

    for prefer in (False, True):
        wheel = run(f"wheel_{prefer}", [pointer(blank), {"frame": 6, "op": "wheel", "ticks": 1},
                    pointer(blank, 8, True), pointer(blank, 9, False)], prefer,
                    extra=("--hover", f"{blank[0]},{blank[1]}"))
        default = json.loads((OUT / f"blank_{prefer}_click.json").read_text(encoding="utf-8"))
        assert wheel["selected"] >= 0 and wheel["selected"] != default["selected"]

    menu = run("menu", click(5, "preview-display-options"))
    controls = menu["controls"]
    assert controls["preview-prefer-visible-renderable"][1] > controls["preview-lua-widgets"][1]
    state = OUT / "state.json"
    if state.exists(): state.unlink()
    toggle = click(5, "preview-display-options") + click(9, "preview-prefer-visible-renderable")
    # Closing the combo at the toolbar avoids altering the selection.
    toggle += click(13, "preview-display-options")
    changed = run("toggle", toggle + [pointer(blank, 17), {"frame": 24, "op": "save-session"}], state=state)
    assert changed["previewState"]["prefer_visible_renderable"] is True
    assert changed["selected"] == menu["selected"]
    assert changed["imageHash"] == probe["imageHash"]
    restored = run("restore", state=state, restore=True)
    assert restored["previewState"]["prefer_visible_renderable"] is True
    back = run("toggle_back", toggle + [pointer(blank, 17), {"frame": 24, "op": "save-session"}], prefer=True, state=state)
    assert back["previewState"]["prefer_visible_renderable"] is False
    assert back["previewHoverName"] == "WidgetPlayerList"
    restored_false = run("restore_false", state=state, restore=True)
    assert restored_false["previewState"]["prefer_visible_renderable"] is False
    inherited = run("inherit", [{"frame": 4, "op": "new-tab", "path": str(SOURCE)}], prefer=True)
    assert all(w["preview"]["prefer_visible_renderable"] for w in inherited["workspaces"])
    data = json.loads(state.read_text(encoding="utf-8"))
    for w in data["workspaces"]: w["preview"].pop("prefer_visible_renderable", None)
    state.write_text(json.dumps(data), encoding="utf-8")
    legacy = run("legacy", state=state, restore=True)
    assert legacy["previewState"]["prefer_visible_renderable"] is False
    dynamics = []
    for prefer in (False, True):
        r = run(f"dynamic_{prefer}", [pointer(row), pointer(row, 6, True), pointer(row, 7, False)], prefer,
                extra=("--lua", "--hover", f"{row[0]},{row[1]}"))
        dynamics.append((r["dynamicSelection"], r["previewHoverName"]))
        assert r["dynamicSelection"] >= 0
    assert dynamics[0] == dynamics[1]
    assert SOURCE.read_bytes() == original
    print("PASS all hit modes")


if __name__ == "__main__":
    main()
