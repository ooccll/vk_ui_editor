"""GUI regression for Animation and SkeletonAnimation clip list layout, editing and playback."""

import argparse
import json
import subprocess
from pathlib import Path

from animation_clip_preview import fixture, write
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_animation_clip_list"


def run_case(exe: Path, name: str, prefab: Path, actions, frames: int):
    script = OUT / (name + "_script.json")
    report = OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    result = subprocess.run([
        str(exe), "--prefab-root", str(prefab.parent), "--no-state", "--no-auto-index",
        "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
        "--edit-script", str(script), "--edit-report", str(report),
        "--open", str(prefab), "--inspect-node", "2",
    ], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0, result.stdout.decode("utf-8", errors="replace")
    payload = json.loads(report.read_text(encoding="utf-8"))
    failures = [event for event in payload["events"] if event.get("error")]
    assert not failures, failures
    return payload


def checkpoints(payload):
    return [event for event in payload["events"] if event.get("op") == "preview-checkpoint"]


def assert_footer(report, component, count):
    prefix = f"{component}:/_clips"
    controls = report["controls"]
    add, number = controls[prefix + ":add"], controls[prefix + ":count"]
    previous = controls[f"{prefix}/{count - 1}:label" if count else prefix + ":label"]
    following = controls[f"{component}:/playOnLoad:label"]
    assert previous[3] <= min(add[1], number[1]) and max(add[3], number[3]) <= following[1]
    assert add[2] <= number[0] and max(add[1], number[1]) < min(add[3], number[3])
    assert add[0] < controls[prefix + ":label"][0]
    for index in range(count):
        assert add[0] == controls[f"{prefix}/{index}:remove"][0]
    assert report["propertyLabels"][prefix + ":count"] == str(count)


def test_dx(exe):
    from tempfile import TemporaryDirectory
    import gui_inspector_edit as ui
    with TemporaryDirectory(prefix="dx-animation-") as temp:
        root = Path(temp)
        prefab, uuid = fixture(root, "Tools/CocosCreator/project_hd")
        ui.OUT = root
        ui.PREFABS = prefab.parent
        ui.PROJECT = prefab.parents[2]
        write(ui.PROJECT / "project.json", {"version": "2.4.9", "ui_solution": "hd"})
        data = json.loads(prefab.read_bytes())
        data[1]["_components"] = [{"__id__": 4}]
        data[2]["_contentSize"].update(width=28, height=28)
        missing = "10000000-0000-4000-8000-999999999999"
        data.append({"__type__": "cc.Animation", "node": {"__id__": 1}, "_enabled": True,
                     "_defaultClip": {"__uuid__": uuid}, "_clips": [{"__uuid__": missing}]})
        button = "4:/_defaultClip:animation-clip-play"
        for backend in ("cpu", "gpu"):
            actions = hover_click(8, "1:section") + [{"frame": 14, "op": "preview-checkpoint"}]
            actions += hover_click(20, button) + [{"frame": 36, "op": "preview-checkpoint"}]
            actions += hover_click(42, button) + [{"frame": 51, "op": "preview-checkpoint"}]
            report, before, after = ui.run(exe, "dx_animation_" + backend, actions, inspect=1, frames=58,
                                            data=data, extra=("--preview-renderer", backend))
            initial, playing, stopped = checkpoints(report)
            assert [row["available"] for row in initial["animationRows"]] == [True, False]
            assert playing["animationPlaying"] and playing["animationRef"] == uuid and playing["animationTime"] > 0
            assert initial["imageHash"] != playing["imageHash"], (backend, initial, playing)
            assert not stopped["animationPlaying"] and stopped["imageHash"] == initial["imageHash"]
            assert before == after and not report["dirty"] and not report["canUndo"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    test_dx(args.exe.resolve())
    OUT.mkdir(parents=True, exist_ok=True)
    project = OUT / "project"
    prefab, first_uuid = fixture(OUT)
    second_uuid = "10000000-0000-4000-8000-000000000004"
    third_uuid = "10000000-0000-4000-8000-000000000005"
    fourth_uuid = "10000000-0000-4000-8000-000000000006"
    for uuid, name, duration in ((second_uuid, "Jump", 0.2),
                                 (third_uuid, "SkeletonIdle", 0.2),
                                 (fourth_uuid, "SkeletonRun", 0.2)):
        write(project / "assets" / "Animation" / (name + ".anim"), {
            "__type__": "cc.AnimationClip", "_name": name, "_duration": duration,
            "sample": 60, "speed": 1, "wrapMode": 1, "curveData": {}, "events": [],
        })
        write(project / "assets" / "Animation" / (name + ".anim.meta"),
              {"uuid": uuid, "importer": "animation-clip"})

    data = json.loads(prefab.read_text(encoding="utf-8"))
    data[2]["_components"].append({"__id__": 4})
    data[2]["_components"].append({"__id__": 5})
    data.extend([
        {"__type__": "cc.Animation", "node": {"__id__": 2}, "_enabled": True,
         "_defaultClip": {"__uuid__": first_uuid},
         "_clips": [{"__uuid__": first_uuid}, {"__uuid__": second_uuid}],
         "playOnLoad": False, "playOnLoadDelay": -1, "playOnLoadDelayRandomMin": -1,
         "playOnLoadDelayRandomMax": -1, "playOnVisible": False, "playOnVisibleDelay": -1,
         "playOnVisibleDelayRandomMin": -1, "playOnVisibleDelayRandomMax": -1},
        {"__type__": "cc.SkeletonAnimation", "node": {"__id__": 2}, "_enabled": True,
         "_defaultClip": {"__uuid__": third_uuid},
         "_clips": [{"__uuid__": third_uuid}, {"__uuid__": fourth_uuid}],
         "playOnLoad": False, "playOnLoadDelay": -1, "playOnLoadDelayRandomMin": -1,
         "playOnLoadDelayRandomMax": -1, "playOnVisible": False, "playOnVisibleDelay": -1,
         "playOnVisibleDelayRandomMin": -1, "playOnVisibleDelayRandomMax": -1,
         "_model": None},
    ])
    prefab.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    initial = run_case(args.exe.resolve(), "initial", prefab, [
        {"frame": 4, "op": "preview-checkpoint"},
    ], 8)
    controls = initial["controls"]
    assert "4:/_clips:expand" in controls and "5:/_clips:expand" in controls
    assert "4:/_clips/0:animation-clip-play" in controls
    assert "5:/_clips/1:animation-clip-play" in controls
    assert_footer(initial, 4, 2)
    assert_footer(initial, 5, 2)
    initial_point = checkpoints(initial)[0]
    assert [row["name"] for row in initial_point["animationRows"]] == [
        "Move", "Jump", "SkeletonIdle", "SkeletonRun"
    ]
    before = prefab.read_bytes()

    collapse_node = hover_click(4, "2:section")
    remove_both = collapse_node + hover_click(10, "4:/_clips/1:remove") + hover_click(16, "4:/_clips/0:remove")
    empty = run_case(args.exe.resolve(), "empty", prefab, remove_both, 22)
    assert empty["document"][4]["_clips"] == []
    assert_footer(empty, 4, 0)
    assert empty["controls"]["4:/_clips:add"][0] == controls["4:/_clips/0:remove"][0]

    added = run_case(args.exe.resolve(), "add_first", prefab, remove_both + hover_click(22, "4:/_clips:add"), 28)
    assert added["document"][4]["_clips"] == [None]
    assert_footer(added, 4, 1)

    collapsed = run_case(args.exe.resolve(), "collapsed", prefab,
                         collapse_node + hover_click(10, "4:/_clips:expand"), 16)
    assert "4:/_clips:expand" in collapsed["controls"]
    assert all(key not in collapsed["controls"] for key in ("4:/_clips:add", "4:/_clips:count", "4:/_clips/0:label"))
    assert_footer(collapsed, 5, 2)
    assert prefab.read_bytes() == before

    play = run_case(args.exe.resolve(), "play_switch_stop", prefab, [
        {"frame": 2, "op": "click", "target": "4:/_clips/0:animation-clip-play"},
        {"frame": 3, "op": "release", "target": "4:/_clips/0:animation-clip-play"},
        {"frame": 8, "op": "preview-checkpoint"},
        {"frame": 12, "op": "click", "target": "4:/_clips/1:animation-clip-play"},
        {"frame": 13, "op": "release", "target": "4:/_clips/1:animation-clip-play"},
        {"frame": 15, "op": "preview-checkpoint"},
        {"frame": 18, "op": "click", "target": "4:/_clips/1:animation-clip-play"},
        {"frame": 19, "op": "release", "target": "4:/_clips/1:animation-clip-play"},
        {"frame": 21, "op": "preview-checkpoint"},
        {"frame": 32, "op": "click", "target": "4:/_clips/0:animation-clip-play"},
        {"frame": 33, "op": "release", "target": "4:/_clips/0:animation-clip-play"},
        {"frame": 35, "op": "preview-checkpoint"},
    ], 40)
    points = checkpoints(play)
    assert points[0]["animationPlaying"] and points[0]["animationRef"] == first_uuid
    assert points[1]["animationPlaying"] and points[1]["animationRef"] == second_uuid
    assert not points[2]["animationPlaying"] and points[2]["animationTime"] == 0
    assert points[3]["animationPlaying"] and points[3]["animationRef"] == first_uuid
    assert prefab.read_bytes() == before

    once = run_case(args.exe.resolve(), "play_once", prefab, [
        {"frame": 2, "op": "click", "target": "4:/_clips/1:animation-clip-play"},
        {"frame": 3, "op": "release", "target": "4:/_clips/1:animation-clip-play"},
        {"frame": 70, "op": "preview-checkpoint"},
    ], 72)
    point = checkpoints(once)[0]
    assert not point["animationPlaying"] and point["animationRef"] == second_uuid
    assert prefab.read_bytes() == before
    print("PASS Animation/SkeletonAnimation clip list footer, editing, expansion, switching, stop and one-shot playback")


if __name__ == "__main__":
    main()
