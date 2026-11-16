"""Optional real-client check: native pixels, persistent historical image and live replacement."""
import json
from pathlib import Path
import subprocess
from PIL import Image
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_sfx_warm_cache"
PSS = "data/source/other/HD特效/UI_M/Pss/Skill/SkillNew/UIxinFaSelect.pss"


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / "CachePreview.prefab"
    source.write_text(json.dumps([
        {"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Effect", components=(2,)),
        {"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True,
         "pssPath": PSS, "loop": True, "z": .5}], ensure_ascii=False), encoding="utf-8")
    original = source.read_bytes()

    def run(name, waits, frames):
        script = OUT / (name + "_script.json")
        report = OUT / (name + ".json")
        actions = ui.click(3, "2:/pssPath:choose") + waits
        script.write_text(json.dumps(actions), encoding="utf-8")
        result = subprocess.run([str(ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"),
            "--no-state", "--no-auto-index", "--prefab-root", str(OUT), "--open", str(source),
            "--inspect-node", "1", "--sfx-root", "G:/HD/sword3-products/client", "--ui-scale", "1",
            "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)],
            cwd=ROOT, capture_output=True, timeout=40)
        assert result.returncode == 0, result.stderr.decode("utf-8", errors="replace")
        state = json.loads(report.read_text(encoding="utf-8"))
        assert source.read_bytes() == original and not state["dirty"]
        assert not [e for e in state["events"] if e["error"]], state["events"]
        assert not state["pssPicker"]["error"], state["pssPicker"]
        return state

    settled = [{"frame": n, "op": "wait", "ms": 5000} for n in (7, 11, 15)]
    first = run("populate", settled, 45)
    assert first["pssPicker"]["liveFrame"] and first["pssPicker"]["thumbnailStored"], first["pssPicker"]
    box = first["controls"]["pss:image"]
    pixels = Image.open(OUT / "populate.png").convert("RGB").crop(tuple(map(int, box))).getextrema()
    assert max(hi for lo, hi in pixels) > 80, "native preview had no visible light"

    history = run("history", [{"frame": 7, "op": "wait", "ms": 1800}], 11)
    p = history["pssPicker"]
    assert p["thumbnailHit"] and p["hasPreviewImage"], p
    if p["cachedPreview"]:
        assert not p["liveFrame"] and not p["hasFrame"], "historical image reported as live playback"
    refreshed = run("refreshed", settled, 45)
    p = refreshed["pssPicker"]
    assert p["thumbnailHit"] and p["liveFrame"] and not p["cachedPreview"], p
    print("PASS real XinFa pixels, persisted thumbnail, historical/live distinction, live replacement, unchanged prefab")


if __name__ == "__main__":
    main()
