"""Exercise flat and directory-tree prefab list views through real ImGui frames."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_list_view"
PREFABS = OUT / "project" / "assets" / "Prefab"


def fixture():
    from gui_inspector_edit import fixture as make_fixture
    return make_fixture()


def write_prefab(path: Path, text: str):
    path.parent.mkdir(parents=True, exist_ok=True)
    data = fixture()
    data[2]["_string"] = data[2]["_N$string"] = text
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")


def hover_click(frame: int, target: str):
    return [
        {"frame": frame - 1, "op": "hover", "target": target},
        {"frame": frame, "op": "click", "target": target},
        {"frame": frame + 1, "op": "release", "target": target},
    ]


def run(exe: Path, name: str, actions=(), state=None, restore=False, index=None):
    script = OUT / (name + "_script.json")
    report = OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    args = [
        str(exe), "--no-auto-index", "--ui-scale", "1", "--shot",
        str(OUT / (name + ".png")), "--shot-frames", "28",
        "--edit-script", str(script), "--edit-report", str(report),
    ]
    if restore:
        args += ["--state-file", str(state)]
    else:
        args += ["--prefab-root", str(PREFABS), "--open", str(PREFABS / "Root.prefab")]
        args += ["--state-file", str(state)] if state else ["--no-state"]
    if index:
        args += ["--index", str(index)]
    process = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    output = process.stdout.decode("utf-8", errors="replace")
    assert process.returncode == 0 and report.exists(), (name, process.returncode, output)
    result = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in result["events"] if event.get("error")], (name, result["events"])
    print("PASS", name, flush=True)
    return result


def build_index(index: Path):
    process = subprocess.run(
        [str(ROOT / "prefab_preview_c++.exe"), "search", "--build-index",
         "--prefab-root", str(PREFABS), "--out", str(index)],
        cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90,
    )
    assert process.returncode == 0, process.stdout.decode("utf-8", errors="replace")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "prefab_gui_imgui.exe")
    args = parser.parse_args()
    if OUT.exists():
        shutil.rmtree(OUT)
    for relative, text in [
        ("Root.prefab", "Root"),
        ("A/One.prefab", "One"),
        ("A/Sub/Two.prefab", "Two"),
        ("B/Three.prefab", "Three"),
    ]:
        write_prefab(PREFABS / relative, text)

    flat = run(args.exe, "flat")
    assert flat["listView"] == "flat"
    assert "results-table" in flat["controls"] and "results-tree" not in flat["controls"]

    tree_actions = hover_click(4, "list-view-directory")
    tree = run(args.exe, "tree", tree_actions)
    assert tree["listView"] == "directory"
    assert "results-tree" in tree["controls"] and "results-table" not in tree["controls"]
    assert {"A", "B"}.issubset(set(tree["expandedDirectories"]))
    assert "result-dir:A" in tree["controls"] and "result-dir:A/Sub" in tree["controls"]

    collapsed = run(args.exe, "tree_collapsed", tree_actions + hover_click(12, "result-dir:A"))
    assert "A" not in collapsed["expandedDirectories"]
    assert "result-dir:A/Sub" not in collapsed["controls"]

    index = OUT / "search.pbi"
    build_index(index)
    searched = run(args.exe, "tree_search", tree_actions + [
        {"frame": 10, "op": "search", "query": "Two"},
    ], index=index)
    assert searched["listView"] == "directory"
    assert "result:Two" in searched["controls"]
    assert "result:One" not in searched["controls"] and "result:Three" not in searched["controls"]

    state = OUT / "session.json"
    saved = run(args.exe, "tree_saved", tree_actions + hover_click(12, "result-dir:A") + [
        {"frame": 18, "op": "save-session"},
    ], state=state)
    assert saved["listView"] == "directory" and "A" not in saved["expandedDirectories"]
    restored = run(args.exe, "tree_restored", state=state, restore=True)
    assert restored["listView"] == "directory"
    assert "A" not in restored["expandedDirectories"]
    assert "results-tree" in restored["controls"]
    print("All list view scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
