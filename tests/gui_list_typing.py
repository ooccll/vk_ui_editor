"""Type-to-select through real ImGui frames, with isolated prefab fixtures."""
import argparse
import json
from pathlib import Path
import subprocess

from PIL import Image

from gui_inspector_edit import fixture
from gui_list_view import hover_click
from gui_workspace_tabs import key

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_list_typing"
PREFABS = OUT / "project" / "assets" / "Prefab"
SOURCE = PREFABS / "AlphaOne.prefab"


def text(frame, value):
    return [{"frame": frame, "op": "text", "value": value}]


def run(exe, name, actions=(), scale=1):
    script, report = OUT / (name + "_script.json"), OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    original = {path: path.read_bytes() for path in PREFABS.rglob("*.prefab")}
    result = subprocess.run([
        str(exe), "--prefab-root", str(PREFABS), "--open", str(SOURCE),
        "--no-state", "--no-auto-index", "--ui-scale", str(scale),
        "--shot", str(OUT / (name + ".png")), "--shot-frames", "28",
        "--edit-script", str(script), "--edit-report", str(report),
    ], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert result.returncode == 0 and report.exists(), (
        name, result.returncode, result.stdout.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in data["events"] if event.get("error")], (name, data["events"])
    assert all(path.read_bytes() == value for path, value in original.items()), name
    return data


def selected_file(report):
    if report["listSelection"] < 0:
        return None
    active = next(page for page in report["workspaces"] if page["id"] == report["activeWorkspace"])
    return Path(active["results"][report["listSelection"]]).stem


def unchanged_preview(report, baseline):
    assert Path(report["current"]) == SOURCE
    assert report["imageHash"] == baseline["imageHash"]
    assert report["imageSize"] == baseline["imageSize"]
    assert not report["unsavedPopup"]


def visible(report, control, view):
    row, viewport = report["controls"][control], report["controls"][view]
    assert viewport[1] <= row[1] < row[3] <= viewport[3], (control, row, viewport)


def selected_pixels(name, report, control):
    row = report["controls"][control]
    with Image.open(OUT / (name + ".png")) as image:
        color = image.convert("RGB").getpixel((int(row[2] - 6), int((row[1] + row[3]) / 2)))
    assert color == (42, 100, 150), (name, "selection highlight", color)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    for relative in (
        "AlphaOne.prefab", "AlphaTwo.prefab", "Beta.prefab", "ZetaOne.prefab",
        "ZetaTwo.prefab", "ZetaThree.prefab", "\u4e2d\u6587\u6587\u4ef6.prefab",
        "AGroup/VisibleAlpha.prefab", "AGroup/VisibleBeta.prefab", "AGroup/Sub/HiddenNested.prefab",
        "HiddenGroup/HiddenPrefab.prefab", "ZLong/ZLongFile.prefab",
    ) + tuple(f"D{i:03}/Filler{i:03}.prefab" for i in range(60)):
        path = PREFABS / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(fixture(), ensure_ascii=False), encoding="utf-8")

    baseline = run(args.exe, "baseline")
    focus = hover_click(3, "result:AlphaOne")
    for name, actions, expected in (
        ("prefix_mixed_case", focus + text(6, "zEt") + text(8, "aTWo"), "ZetaTwo"),
        ("single_character", focus + text(6, "z"), "ZLongFile"),
        ("repeat_cycle", focus + text(6, "z") + text(8, "z") + text(10, "z"), "ZetaThree"),
        ("repeat_wrap", focus + text(6, "z") + text(8, "z") + text(10, "z") + text(12, "z"), "ZetaTwo"),
        ("chinese", focus + text(6, "\u4e2d\u6587"), "\u4e2d\u6587\u6587\u4ef6"),
        ("no_match", focus + text(6, "AlphaMissing"), "AlphaOne"),
        ("timeout_reset", focus + text(6, "Al") + [{"frame": 8, "op": "wait", "ms": 2000}] + text(9, "Beta"), "Beta"),
        ("escape_reset", focus + text(6, "Al") + key(8, "escape") + text(10, "Beta"), "Beta"),
        ("canvas_ignores_typing", hover_click(3, "preview-canvas") + text(6, "ZetaTwo"), "AlphaOne"),
        ("popup_ignores_typing", focus + hover_click(8, "result:AlphaOne", button=1) + text(11, "ZetaTwo"), "AlphaOne"),
    ):
        report = run(args.exe, name, actions)
        assert selected_file(report) == expected, (name, selected_file(report), expected)
        unchanged_preview(report, baseline)
        print("PASS", name, flush=True)

    search = run(args.exe, "search_input", focus + text(6, "z") + hover_click(10, "search-query") + text(13, "ZetaTwo"))
    assert selected_file(search) == "ZLongFile"
    assert search["workspaces"][0]["search"] == "ZetaTwo"
    unchanged_preview(search, baseline)
    print("PASS search_input", flush=True)

    copied = run(args.exe, "copy_selected", focus + text(6, "ZetaThree") + key(10, "ctrl") + key(10, "c"))
    assert copied["clipboard"] == "ZetaThree"
    unchanged_preview(copied, baseline)
    print("PASS copy_selected", flush=True)

    moved = run(args.exe, "arrows_still_preview", focus + text(6, "AlphaTwo") + key(10, "down"))
    assert selected_file(moved) == "Beta" and Path(moved["current"]).stem == "Beta"
    assert not moved["directorySelection"]
    print("PASS arrows_still_preview", flush=True)

    moved_up = run(args.exe, "arrow_up_starts_at_match", focus + text(6, "AlphaTwo") + key(10, "up"))
    assert selected_file(moved_up) == "AlphaOne" and Path(moved_up["current"]).stem == "AlphaOne"
    print("PASS arrow_up_starts_at_match", flush=True)

    first_boundary = run(args.exe, "arrow_up_at_first_match", focus + text(6, "HiddenNested") + key(10, "up"))
    assert selected_file(first_boundary) == "HiddenNested" and Path(first_boundary["current"]).stem == "AlphaOne"
    last_boundary = run(args.exe, "arrow_down_at_last_match", focus + text(6, "\u4e2d\u6587\u6587\u4ef6") + key(10, "down"))
    assert selected_file(last_boundary) == "\u4e2d\u6587\u6587\u4ef6" and Path(last_boundary["current"]).stem == "AlphaOne"
    print("PASS arrow_boundary_after_match", flush=True)

    tree = hover_click(3, "list-view-directory") + [{"frame": 6, "op": "list-scroll", "results": 0}]
    opened = tree + hover_click(9, "result-dir:AGroup")
    for name, actions, expected, directories, folder in (
        ("hidden_prefab_ignored", tree + text(8, "HiddenPrefab"), "AlphaOne", set(), ""),
        ("hidden_subtree_ignored", opened + text(12, "HiddenNested"), None, {"AGroup"}, "AGroup"),
        ("visible_prefab", opened + text(12, "VisibleBeta"), "VisibleBeta", {"AGroup"}, ""),
        ("visible_subdirectory", opened + text(12, "Sub"), None, {"AGroup"}, "AGroup/Sub"),
        ("directory_stays_collapsed", tree + text(8, "HiddenGroup"), None, set(), "HiddenGroup"),
        ("expanded_nested_prefab", opened + hover_click(13, "result-dir:AGroup/Sub") + text(16, "HiddenNested"), "HiddenNested", {"AGroup", "AGroup/Sub"}, ""),
        ("collapsed_again_ignored", opened + hover_click(13, "result-dir:AGroup/Sub") + hover_click(18, "result-dir:AGroup/Sub") + text(21, "HiddenNested"), None, {"AGroup"}, "AGroup/Sub"),
        ("view_switch_resets", focus + text(6, "z") + hover_click(10, "list-view-directory") + text(13, "AGroup"), None, set(), "AGroup"),
    ):
        report = run(args.exe, name, actions)
        assert selected_file(report) == expected, (name, selected_file(report), expected)
        assert set(report["expandedDirectories"]) == directories, (name, report["expandedDirectories"])
        assert report["directorySelection"] == folder, (name, report["directorySelection"])
        unchanged_preview(report, baseline)
        if folder:
            visible(report, "result-dir:" + folder, "results-tree")
        print("PASS", name, flush=True)

    directory_down = run(args.exe, "directory_arrow_down_starts_at_match",
                          opened + text(12, "VisibleBeta") + key(16, "down"))
    assert selected_file(directory_down) == "Filler000" and Path(directory_down["current"]).stem == "Filler000"
    assert set(directory_down["expandedDirectories"]) == {"AGroup", "D000"}
    visible(directory_down, "result:Filler000", "results-tree")
    directory_up = run(args.exe, "directory_arrow_up_starts_at_match",
                        opened + text(12, "VisibleBeta") + key(16, "up"))
    assert selected_file(directory_up) == "VisibleAlpha" and Path(directory_up["current"]).stem == "VisibleAlpha"
    print("PASS directory_arrow_starts_at_match", flush=True)

    for name, actions, expected, directories in (
        ("folder_down_enters_nested", tree + text(8, "AGroup") + key(12, "down"),
         "HiddenNested", {"AGroup", "AGroup/Sub"}),
        ("folder_up_previous_file", tree + text(8, "HiddenGroup") + key(12, "up"),
         "Filler059", {"D059"}),
        ("folder_down_enters_file", tree + text(8, "HiddenGroup") + key(12, "down"),
         "HiddenPrefab", {"HiddenGroup"}),
        ("file_up_enters_collapsed_subtree", opened + text(12, "VisibleAlpha") + key(16, "up"),
         "HiddenNested", {"AGroup", "AGroup/Sub"}),
    ):
        report = run(args.exe, name, actions)
        assert selected_file(report) == expected and Path(report["current"]).stem == expected, name
        assert set(report["expandedDirectories"]) == directories, (name, report["expandedDirectories"])
        assert not report["directorySelection"] and not report["unsavedPopup"]
        visible(report, "result:" + expected, "results-tree")
        print("PASS", name, flush=True)
    boundary = run(args.exe, "first_folder_up_stops", tree + text(8, "AGroup") + key(12, "up"))
    assert boundary["directorySelection"] == "AGroup" and boundary["listSelection"] == -1
    assert not boundary["expandedDirectories"]
    unchanged_preview(boundary, baseline)
    print("PASS first_folder_up_stops", flush=True)

    for scale in (1, 2):
        folder_name = f"directory_scroll_{scale}"
        folder = run(args.exe, folder_name, tree + text(8, "ZLong"), scale=scale)
        assert folder["directorySelection"] == "ZLong" and not folder["expandedDirectories"]
        assert folder["listScroll"][0] > 0
        visible(folder, "result-dir:ZLong", "results-tree")
        selected_pixels(folder_name, folder, "result-dir:ZLong")
        unchanged_preview(folder, baseline)
        file_name = f"file_scroll_{scale}"
        file = run(args.exe, file_name, focus + text(6, "ZetaThree"), scale=scale)
        assert selected_file(file) == "ZetaThree" and file["listScroll"][0] > 0
        visible(file, "result:ZetaThree", "results-table")
        unchanged_preview(file, baseline)
        print("PASS", folder_name, file_name, flush=True)

    print("All prefab list typing checks passed.")


if __name__ == "__main__":
    main()
