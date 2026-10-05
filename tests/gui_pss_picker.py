"""Exercise the PSS modal through actual ImGui controls and the installed native engine."""
import json
from pathlib import Path
import subprocess
from PIL import Image
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_pss_picker"
CLIENT = "G:/HD/sword3-products/client"
BASE = "data/source/other/HD特效/UI_M/Pss/Public/"
CURRENT = BASE + "UI_SquareRing.pss"
CANDIDATE = BASE + "UI_通用背景光线.pss"


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / "Picker.prefab"
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Effect", components=(2,), children=(3,)),
            {"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True, "loop": True,
             "pssPath": CURRENT.replace("/", "\\"), "z": .5}, ui.node("Other", parent=1)]
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    original = source.read_bytes()

    def run(name, actions, frames=48, client=CLIENT, play=False):
        script = OUT / (name + "_script.json")
        script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
        report = OUT / (name + ".json")
        cmd = [str(ROOT / "gui_imgui/build/prefab_gui_imgui.exe"), "--no-state", "--no-auto-index",
               "--ui-scale", "1", "--prefab-root", str(OUT), "--open", str(source), "--inspect-node", "1",
               "--sfx-root", client, "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
               "--edit-script", str(script), "--edit-report", str(report)]
        if play:
            cmd.append("--sfx-play")
        result = subprocess.run(cmd, capture_output=True, cwd=ROOT, timeout=45)
        assert result.returncode == 0, (name, result.stdout, result.stderr)
        state = json.loads(report.read_text(encoding="utf-8"))
        assert not [e for e in state["events"] if e["error"]], state["events"]
        assert source.read_bytes() == original
        assert len(state["sfxEngines"]) == 1 and state["sfxEngines"][0]["launches"] == 1, state["sfxEngines"]
        print("PASS", name, state["pssPicker"])
        return state

    opened = ui.click(3, "2:/pssPath:choose") + [
        {"frame":7,"op":"wait","ms":5000}, {"frame":10,"op":"wait","ms":300},
        {"frame":14,"op":"wait","ms":2500}, {"frame":18,"op":"wait","ms":300}]
    seek = [{"frame":22,"op":"click","target":"pss:time","x":.4},
            {"frame":23,"op":"release","target":"pss:time","x":.4},
            {"frame":26,"op":"wait","ms":500}, {"frame":29,"op":"hover","target":"pss:fit"}]
    preview = run("preview", opened + seek)
    p = preview["pssPicker"]
    assert p["open"] and p["count"] > 30000 and p["hasFrame"] and p["prepared"] and not p["playing"], p
    assert p["pending"] == CURRENT and not preview["dirty"] and not preview["sfx"]["hasFrame"]
    # Verify that the image area contains actual effect pixels, not merely a ready flag.
    box = preview["controls"]["pss:image"]
    shot = Image.open(OUT / "preview.png").convert("RGB")
    pixels = shot.crop(tuple(int(v) for v in box)).getextrema()
    assert max(hi for lo, hi in pixels) > 80, pixels

    zoom = run("zoom", opened + seek + ui.wheel(31,"pss:image",2))
    assert zoom["pssPicker"]["scale"] > p["scale"], zoom["pssPicker"]
    fitted = run("fit", opened + seek + ui.wheel(31,"pss:image",2) + ui.click(35,"pss:fit"))
    assert abs(fitted["pssPicker"]["scale"]-p["scale"]) < .0001

    search = ui.text_edit(21,"pss:search","通用背景",enter=False)
    choose = ui.click(29,"pss:file:"+CANDIDATE)
    wait = [{"frame":32,"op":"wait","ms":300},{"frame":36,"op":"wait","ms":2500},
            {"frame":39,"op":"wait","ms":300}]
    pending = run("candidate", opened + search + choose + wait)
    assert pending["pssPicker"]["pending"] == CANDIDATE and pending["pssPicker"]["filtered"] == 2
    assert not pending["dirty"] and pending["document"] == data
    confirmed = run("confirm", opened + search + choose + wait + ui.click(42,"pss:confirm"),frames=52)
    expected = json.loads(json.dumps(data));expected[2]["pssPath"] = CANDIDATE.replace("/","\\")
    assert confirmed["dirty"] and confirmed["document"] == expected
    assert not confirmed["pssPicker"]["open"] and not confirmed["sfx"]["playing"] and confirmed["sfx"]["time"] == 0
    cancelled = run("cancel", opened + search + choose + wait + ui.click(42,"pss:cancel"),frames=52)
    assert not cancelled["dirty"] and cancelled["document"] == data and not cancelled["pssPicker"]["open"]
    same = run("same", opened + ui.click(22,"pss:confirm"))
    assert not same["dirty"] and same["document"] == data
    changed = run("node_change", opened + [{"frame":22,"op":"inspect","id":3}])
    assert not changed["pssPicker"]["open"] and not changed["dirty"]
    missing = run("missing_root", ui.click(3,"2:/pssPath:choose") + [{"frame":7,"op":"wait","ms":500}],
                  client=str(OUT/"missing-client"))
    assert missing["pssPicker"]["open"] and missing["pssPicker"]["count"] == 0 and not missing["dirty"]
    print("PASS PSS modal browsing, native preview, seek, fit, zoom, Chinese search, confirm/cancel, missing root and owner cancellation")


if __name__ == "__main__":
    main()
