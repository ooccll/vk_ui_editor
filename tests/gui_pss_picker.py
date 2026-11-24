"""Exercise the PSS modal through actual ImGui controls and the installed native engine."""
import json
import argparse
from pathlib import Path
import subprocess
import threading
import time
from PIL import Image
import gui_inspector_edit as ui

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_pss_picker"
CLIENT = "G:/HD/sword3-products/client"
BASE = "data/source/other/HD特效/UI_M/Pss/Public/"
CURRENT = BASE + "UI_SquareRing.pss"
CANDIDATE = BASE + "UI_通用背景光线.pss"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--extended", action="store_true")
    parser.add_argument("--catalog-only", action="store_true")
    args = parser.parse_args()
    extended = args.extended
    OUT.mkdir(parents=True, exist_ok=True)
    source = OUT / "Picker.prefab"
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Effect", components=(2,), children=(3,)),
            {"__type__": "cc.SFX", "node": ui.ref(1), "_enabled": True, "loop": True,
             "pssPath": CURRENT.replace("/", "\\"), "z": .5}, ui.node("Other", parent=1)]
    source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    original = source.read_bytes()

    def run(name, actions, frames=48, client=CLIENT, play=False, launches=1):
        script = OUT / (name + "_script.json")
        script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
        report = OUT / (name + ".json")
        cmd = [str(ROOT / "gui_imgui/build/vk_ui_editor_debug.exe"), "--no-state", "--no-auto-index",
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
        assert len(state["sfxEngines"]) == 1 and state["sfxEngines"][0]["launches"] == launches, state["sfxEngines"]
        print("PASS", name, state["pssPicker"])
        return state

    if args.catalog_only:
        client = OUT / "catalog-client"
        base = client / "data/source/other/HD特效"
        for rel in ["A/同名.pss", "B/同名.pss", "Root.PSS", "ignore.txt"]:
            path = base/rel;path.parent.mkdir(parents=True,exist_ok=True);path.write_bytes(b"test fixture")
        open_catalog = ui.click(3,"2:/pssPath:choose") + [{"frame":7,"op":"wait","ms":500}]
        duplicate = run("duplicate_search", open_catalog + ui.text_edit(11,"pss:search","同名",enter=False),client=str(client))
        assert duplicate["pssPicker"]["count"]==3 and duplicate["pssPicker"]["filtered"]==2
        assert duplicate["pssPicker"]["pending"]=="" and not duplicate["dirty"]
        assert "pss:loading" not in duplicate["controls"] and "pss:time" not in duplicate["controls"]
        selected = open_catalog + ui.click(11,"pss:dir:A") + ui.click(15,"pss:row:0") + [
            {"frame":17,"op":"reference-checkpoint"},
            {"frame":19,"op":"wait","ms":300},{"frame":23,"op":"wait","ms":500}]
        failed = run("failed_preview",selected,client=str(client))
        loading = next(event["controls"] for event in failed["events"] if event["op"] == "reference-checkpoint")
        assert "pss:play" in loading and "pss:loading" in loading and "pss:time" not in loading
        assert failed["pssPicker"]["error"] and failed["pssPicker"]["canConfirm"] and failed["pssPicker"]["filtered"]==1
        assert "pss:retry" in failed["controls"]
        assert "pss:loading" not in failed["controls"] and "pss:time" not in failed["controls"]
        accepted = run("accept_failed_preview",selected+ui.click(27,"pss:confirm"),client=str(client))
        assert accepted["document"][2]["pssPath"]=="data\\source\\other\\HD特效\\A\\同名.pss" and accepted["dirty"]
        retry = run("retry_failed_preview",selected+ui.click(27,"pss:retry")+[{"frame":31,"op":"wait","ms":500}],client=str(client),launches=2)
        assert retry["pssPicker"]["error"]
        # Remove only this test-owned file while the modal is displaying it.
        def remove_selected():
            time.sleep(2)
            (base/"A/同名.pss").unlink()
        worker=threading.Thread(target=remove_selected);worker.start()
        try:
            deleted=run("deleted_file",selected+[{"frame":27,"op":"wait","ms":3000}]+ui.click(30,"pss:refresh")+
                [{"frame":34,"op":"wait","ms":500}],client=str(client))
        finally:worker.join()
        assert not deleted["pssPicker"]["canConfirm"] and deleted["pssPicker"]["error"] and not deleted["dirty"]
        print("PASS duplicate names, recursive directory filter, outside current path, engine failure confirmation/retry, deleted file")
        return

    if extended:
        main_ready = [{"frame":3,"op":"wait","ms":5000}, {"frame":7,"op":"wait","ms":2000},
            {"frame":11,"op":"click","target":"2:sfx-time","x":.32},
            {"frame":12,"op":"release","target":"2:sfx-time","x":.32},
            {"frame":15,"op":"wait","ms":300}]
        popup = ui.click(18,"2:/pssPath:choose") + [{"frame":21,"op":"preview-checkpoint"},
            {"frame":23,"op":"wait","ms":3000}, {"frame":27,"op":"wait","ms":2500}]
        candidate = ui.click(30,"pss:file:"+CANDIDATE) + [{"frame":34,"op":"wait","ms":300},
            {"frame":38,"op":"wait","ms":2500}, {"frame":42,"op":"wait","ms":300},
            {"frame":45,"op":"preview-checkpoint"}]
        restored = run("canvas_preserved",main_ready+popup+candidate+ui.click(46,"pss:cancel")+
            [{"frame":50,"op":"wait","ms":300}],frames=55)
        checkpoints = [e for e in restored["events"] if e["op"]=="preview-checkpoint"]
        assert all(c["hasFrame"] for c in checkpoints),checkpoints
        assert checkpoints[0]["imageHash"] == checkpoints[1]["imageHash"] == restored["imageHash"],checkpoints
        assert checkpoints[0]["time"] == checkpoints[1]["time"] == restored["sfx"]["time"]
        assert not restored["sfx"]["playing"] and not restored["dirty"]
        # Rapid candidate selection, refresh and double click acceptance.
        opened = ui.click(3,"2:/pssPath:choose") + [{"frame":7,"op":"wait","ms":5000},
            {"frame":10,"op":"wait","ms":300}, {"frame":14,"op":"wait","ms":2500}]
        rapid = run("rapid_candidates",opened+ui.click(18,"pss:file:"+CANDIDATE)+ui.click(21,"pss:file:"+CURRENT)+
            [{"frame":24,"op":"wait","ms":300}, {"frame":28,"op":"wait","ms":2500},
             {"frame":32,"op":"wait","ms":300}])
        assert Path(rapid["pssPicker"]["pending"]) == Path(CURRENT) and rapid["pssPicker"]["hasFrame"] and not rapid["dirty"]
        refreshed = run("refresh",opened+ui.click(19,"pss:refresh")+[{"frame":23,"op":"wait","ms":3500}])
        assert refreshed["pssPicker"]["count"]>30000 and Path(refreshed["pssPicker"]["pending"]) == Path(CURRENT)
        accepted = run("double_click",opened+ui.click(18,"pss:file:"+CANDIDATE)+ui.click(20,"pss:file:"+CANDIDATE))
        assert not accepted["pssPicker"]["open"] and accepted["document"][2]["pssPath"]==CANDIDATE.replace("/","\\")
        escaped = run("escape",opened+[{"frame":20,"op":"key","key":"escape","down":True},
            {"frame":21,"op":"key","key":"escape","down":False}])
        assert not escaped["pssPicker"]["open"] and not escaped["dirty"]
        print("PASS main canvas preserved, rapid candidates, refresh, double-click and Escape")
        return

    opened = ui.click(3, "2:/pssPath:choose") + [
        {"frame":7,"op":"wait","ms":5000}, {"frame":10,"op":"wait","ms":300},
        {"frame":14,"op":"wait","ms":2500}, {"frame":18,"op":"wait","ms":300}]
    seek = [{"frame":20,"op":"wait-directory-refresh","controls":["pss:time"]},
            {"frame":22,"op":"click","target":"pss:time","x":.4},
            {"frame":23,"op":"release","target":"pss:time","x":.4},
            {"frame":26,"op":"wait","ms":500}, {"frame":29,"op":"hover","target":"pss:fit"}]
    preview = run("preview", opened + seek)
    p = preview["pssPicker"]
    assert p["open"] and p["count"] > 30000 and p["hasFrame"] and p["prepared"] and not p["playing"], p
    assert Path(p["pending"]) == Path(CURRENT) and not preview["dirty"] and not preview["sfx"]["hasFrame"]
    assert "pss:time" in preview["controls"] and "pss:loading" not in preview["controls"]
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
