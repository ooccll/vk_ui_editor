"""Exercise flat and directory-tree prefab list views through real ImGui frames."""
import argparse
import json
import math
from pathlib import Path
import shutil
import subprocess

from PIL import Image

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


def hover_click(frame: int, target: str, button=0, x=0.5):
    return [
        {"frame": frame - 1, "op": "hover", "target": target, "x": x},
        {"frame": frame, "op": "click", "target": target, "button": button, "x": x},
        {"frame": frame + 1, "op": "release", "target": target, "button": button, "x": x},
    ]


def run(exe: Path, name: str, actions=(), state=None, restore=False, index=None, scale=1,
        source=PREFABS / "Root.prefab", frames=28, root=PREFABS):
    original = {path: path.read_bytes() for path in root.rglob("*.prefab")}
    script = OUT / (name + "_script.json")
    report = OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    args = [
        str(exe), "--no-auto-index", "--ui-scale", str(scale), "--shot",
        str(OUT / (name + ".png")), "--shot-frames", str(frames),
        "--edit-script", str(script), "--edit-report", str(report),
    ]
    if restore:
        args += ["--state-file", str(state)]
    else:
        args += ["--prefab-root", str(root)]
        if source is not None:
            args += ["--open", str(source)]
        args += ["--state-file", str(state)] if state else ["--no-state"]
    if index:
        args += ["--index", str(index)]
    process = subprocess.run(args, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    output = process.stdout.decode("utf-8", errors="replace")
    assert process.returncode == 0 and report.exists(), (name, process.returncode, output)
    result = json.loads(report.read_text(encoding="utf-8"))
    assert not [event for event in result["events"] if event.get("error")], (name, result["events"])
    assert all(path.read_bytes() == data for path, data in original.items()), name + ": source prefab changed"
    print("PASS", name, flush=True)
    return result


def build_index(index: Path, root=PREFABS):
    process = subprocess.run(
        [str(ROOT / "prefab_preview_c++.exe"), "search", "--build-index",
         "--prefab-root", str(root), "--out", str(index)],
        cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90,
    )
    assert process.returncode == 0, process.stdout.decode("utf-8", errors="replace")


def described_index():
    index = OUT / "descriptions.json"
    build_index(index)
    data = json.loads(index.read_text(encoding="utf-8"))
    for item in data["items"]:
        filename = Path(item["rel_path"]).stem
        if filename in ("One", "Second") or filename.startswith("Item"):
            item["tab_descs"] = ["预制说明"]
    index.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
    return index


def assert_opened(report, relative):
    assert Path(report["current"]).resolve() == (PREFABS / relative).resolve(), report["current"]
    active = next(page for page in report["workspaces"] if page["id"] == report["activeWorkspace"])
    assert Path(active["results"][report["listSelection"]]).resolve() == Path(report["current"]).resolve()


def assert_row_pixels(name, report, filename, selected=False):
    controls = report["controls"]
    row = controls["result:" + filename]
    text = controls["result-text:" + filename]
    with Image.open(OUT / (name + ".png")) as shot:
        image = shot.convert("RGB")
    for key in ("result-text:", "result-desc:"):
        rect = controls.get(key + filename)
        if rect is None:
            continue
        assert row[0] <= rect[0] < rect[2] <= row[2]
        assert row[1] <= rect[1] < rect[3] <= row[3]
        pixels = image.crop((math.floor(rect[0]), math.floor(rect[1]),
                             math.ceil(rect[2]), math.ceil(rect[3]))).tobytes()
        assert sum(min(pixels[i:i + 3]) > 120 for i in range(0, len(pixels), 3)) > 4, \
            (name, "文字未画在点击行内", key)
    if selected:
        # Sample the selected background beside the text at the text's vertical center.
        sample = image.getpixel((int(row[2] - 6), int((text[1] + text[3]) / 2)))
        assert sample == (42, 100, 150), (name, "选中背景与文字错位", sample)


def assert_tree_alignment(report):
    controls = report["controls"]
    directory_x = [controls["result-dir-text:" + path][0] for path in ("A", "A/Sub", "A/Sub/Deep")]
    step = directory_x[1] - directory_x[0]
    assert step > 0
    assert abs(directory_x[2] - directory_x[1] - step) < 1, "每层目录缩进不一致"
    assert abs(controls["result-text:Root"][0] - directory_x[0]) < 1, "根目录文件未与顶层目录名称对齐"
    for filename, sibling_x in (("One", directory_x[1]), ("Second", directory_x[1]), ("Two", directory_x[2])):
        assert abs(controls["result-text:" + filename][0] - sibling_x) < 1, "同级文件与目录名称未对齐"
    for filename, parent_x in (("One", directory_x[0]), ("Two", directory_x[1]), ("DeepFile", directory_x[2])):
        assert abs(controls["result-text:" + filename][0] - parent_x - step) < 1, "文件未比父目录名称缩进一层"


def interaction_tests(exe, tree_actions):
    write_prefab(PREFABS / "A/Second.prefab", "Second")
    write_prefab(PREFABS / "A/VeryLongPrefabNameThatMustStayOnOneLine.prefab", "Long")
    index = described_index()
    leave_list = [{"frame": 24, "op": "hover", "target": "preview-canvas"}]
    for scale in (1, 1.5, 2):
        for width in (360, 160):
            suffix = f"{scale}_{width}"
            setup = [{"frame": 1, "op": "list-panel", "width": width * scale}] + tree_actions
            layout_name = "row_layout_" + suffix
            expand = hover_click(8, "result-dir:A/Sub") + hover_click(12, "result-dir:A/Sub/Deep")
            layout = run(exe, layout_name, setup + expand + leave_list, index=index, scale=scale)
            assert_tree_alignment(layout)
            one = layout["controls"]["result:One"]
            second = layout["controls"]["result:Second"]
            long_row = layout["controls"]["result:VeryLongPrefabNameThatMustStayOnOneLine"]
            assert abs(one[3] - second[1]) < 1.1 * scale, (layout_name, "文件行之间存在空行")
            assert abs(second[3] - long_row[1]) < 1.1 * scale
            assert abs((one[3] - one[1]) - (long_row[3] - long_row[1])) < scale
            assert_row_pixels(layout_name, layout, "One")
            assert_row_pixels(layout_name, layout, "Second")
            assert_row_pixels(layout_name, layout, "VeryLongPrefabNameThatMustStayOnOneLine")
            assert_row_pixels(layout_name, layout, "Two")
            assert_row_pixels(layout_name, layout, "DeepFile")
            for target in ("result-text:One", "result-desc:One", "result-text:Second"):
                name = "click_" + target.replace(":", "_") + "_" + suffix
                picked = run(exe, name, setup + hover_click(10, target) + leave_list, index=index, scale=scale)
                filename = target.split(":")[1]
                assert_opened(picked, f"A/{filename}.prefab")
                assert_row_pixels(name, picked, filename, selected=True)
                assert len(picked["workspaces"]) == 1

    # Nested file rows retain their indentation and the same single-row hit behavior.
    nested = run(exe, "nested_text_click", tree_actions + hover_click(8, "result-dir:A/Sub") +
                 hover_click(14, "result-text:Two") + leave_list, index=index)
    assert_opened(nested, "A/Sub/Two.prefab")
    assert nested["controls"]["result-text:Two"][0] > nested["controls"]["result-text:One"][0]
    assert_row_pixels("nested_text_click", nested, "Two", selected=True)

    # Click the empty part of the row, and exercise each alternate opening route on visible text.
    full_row = run(exe, "full_row_click", tree_actions + hover_click(10, "result:One", x=0.95) +
                   leave_list, index=index)
    assert_opened(full_row, "A/One.prefab")
    for button, name in ((2, "middle_text_open"), (0, "ctrl_text_open")):
        actions = list(tree_actions)
        if button == 0:
            actions += [{"frame": 8, "op": "key", "key": "ctrl", "down": True}]
        actions += hover_click(10, "result-text:One", button=button)
        if button == 0:
            actions += [{"frame": 12, "op": "key", "key": "ctrl", "down": False}]
        opened = run(exe, name, actions + leave_list, index=index)
        assert_opened(opened, "A/One.prefab")
        assert len(opened["workspaces"]) == 2
        assert opened["workspaces"][0]["current"].endswith("Root.prefab")

    menu = tree_actions + hover_click(10, "result-text:One", button=1)
    copied = run(exe, "context_copy_name", menu + hover_click(16, "result-menu-copy-name"), index=index)
    assert copied["clipboard"] == "One" and Path(copied["current"]).name == "Root.prefab"
    context_open = run(exe, "context_open_tab", menu + hover_click(16, "result-menu-open-new-tab"), index=index)
    assert_opened(context_open, "A/One.prefab")
    assert len(context_open["workspaces"]) == 2

    for i in range(80):
        write_prefab(PREFABS / f"ZZ/Item{i:03}.prefab", f"Item{i:03}")
    index = described_index()
    for scale in (1, 1.5, 2):
        setup = tree_actions + hover_click(8, "result-dir:ZZ") + \
            [{"frame": 11, "op": "list-scroll", "results": 1000 * scale}]
        for target in ("result-text:Item040", "result-desc:Item040"):
            name = "scroll_click_" + target.replace(":", "_") + "_" + str(scale)
            picked = run(exe, name, setup + hover_click(14, target) + leave_list, index=index, scale=scale)
            assert_opened(picked, "ZZ/Item040.prefab")
            assert picked["listScroll"][0] > 0
            assert_row_pixels(name, picked, "Item040", selected=True)


def is_visible(report, key):
    # Selectable 的点击矩形包含上下半行间距；可见性以实际文字范围为准。
    text_key = "result-text:" + key[len("result:"):] if key.startswith("result:") else key
    row = report["controls"].get(text_key, report["controls"][key])
    viewport = report["controls"]["results-tree"]
    return viewport[1] <= row[1] < row[3] <= viewport[3]


def initialization_tests(exe):
    enter = hover_click(4, "list-view-directory")
    blank = run(exe, "empty_current_collapsed", enter, source=None)
    assert not blank["current"] and not blank["expandedDirectories"]
    assert blank["listScroll"][0] == 0 and blank["listSelection"] == -1

    for scale in (1, 1.5, 2):
        nested = run(exe, f"initialize_nested_{scale}",
                     [{"frame": 1, "op": "list-panel", "width": 160 * scale}] + enter, scale=scale,
                     source=PREFABS / "A/Sub/Deep/DeepFile.prefab")
        assert set(nested["expandedDirectories"]) == {"A", "A/Sub", "A/Sub/Deep"}
        assert_opened(nested, "A/Sub/Deep/DeepFile.prefab")
        assert is_visible(nested, "result:DeepFile") and is_visible(nested, "result-dir:A/Sub/Deep")
        assert not nested["directoryRevealPending"]

    # Many collapsed siblings push a short directory off-screen; a long directory needs file centering.
    for i in range(60):
        write_prefab(PREFABS / f"D{i:03}/Unused.prefab", f"Unused {i}")
    write_prefab(PREFABS / "ZShort/Short.prefab", "Short")
    write_prefab(PREFABS / "A/Shared.prefab", "A shared")
    write_prefab(PREFABS / "ZZ/Shared.prefab", "ZZ shared")
    index = described_index()
    target = PREFABS / "ZZ/Item050.prefab"
    root_file = run(exe, "root_file_reveal", enter)
    assert not root_file["expandedDirectories"] and root_file["listScroll"][0] > 0
    assert_opened(root_file, "Root.prefab")
    assert is_visible(root_file, "result:Root")
    for scale in (1, 1.5, 2):
        short = run(exe, f"initialize_short_{scale}", enter, scale=scale,
                    source=PREFABS / "ZShort/Short.prefab")
        assert short["expandedDirectories"] == ["ZShort"] and short["listScroll"][0] > 0
        assert is_visible(short, "result:Short") and is_visible(short, "result-dir:ZShort")
        long = run(exe, f"initialize_long_{scale}", enter, scale=scale, source=target)
        assert long["expandedDirectories"] == ["ZZ"] and long["listScroll"][0] > 0
        assert_opened(long, "ZZ/Item050.prefab")
        assert is_visible(long, "result:Item050") and not is_visible(long, "result-dir:ZZ")
        row, viewport = long["controls"]["result:Item050"], long["controls"]["results-tree"]
        assert abs((row[1] + row[3]) / 2 - (viewport[1] + viewport[3]) / 2) < row[3] - row[1]
        manual = run(exe, f"manual_scroll_after_reveal_{scale}", enter +
                     [{"frame": 12, "op": "list-scroll", "results": 0}], scale=scale, source=target)
        assert manual["listScroll"][0] == 0 and not manual["directoryRevealPending"]
        assert not is_visible(manual, "result:Item050")

    exact = run(exe, "same_filename_exact_path", enter,
                source=str(PREFABS / "ZZ/Shared.prefab").replace("\\", "/").swapcase())
    assert_opened(exact, "ZZ/Shared.prefab")
    assert exact["expandedDirectories"] == ["ZZ"] and exact["document"][2]["_string"] == "ZZ shared"
    assert is_visible(exact, "result:Shared")

    source = PREFABS / "A/One.prefab"
    manual = enter + hover_click(8, "result-dir:B")
    reenter = run(exe, "reenter_resets_other_folders", manual + hover_click(12, "list-view-flat") +
                  hover_click(16, "list-view-directory"), source=source)
    assert reenter["expandedDirectories"] == ["A"] and is_visible(reenter, "result:One")
    tab_setup = manual + [{"frame": 11, "op": "list-scroll", "results": 240},
                          {"frame": 14, "op": "new-tab"}]
    empty_tab = run(exe, "new_empty_tab_collapsed", tab_setup, source=source)
    assert empty_tab["activeWorkspace"] == 2 and not empty_tab["current"]
    assert not empty_tab["expandedDirectories"] and empty_tab["listScroll"][0] == 0
    switched = run(exe, "tab_switch_preserves_manual_tree", tab_setup +
                   [{"frame": 19, "op": "activate-tab", "tab": 1}], source=source)
    assert set(switched["expandedDirectories"]) == {"A", "B"}
    assert switched["listScroll"][0] == 240
    opened_tab = run(exe, "new_file_tab_reveal", manual +
                     [{"frame": 14, "op": "new-tab", "path": str(target)}], source=source)
    assert opened_tab["activeWorkspace"] == 2 and opened_tab["expandedDirectories"] == ["ZZ"]
    assert_opened(opened_tab, "ZZ/Item050.prefab")
    assert is_visible(opened_tab, "result:Item050")

    state = OUT / "reveal_session.json"
    saved = run(exe, "save_manual_directories", enter +
                [{"frame": 8, "op": "list-scroll", "results": 0}] + hover_click(12, "result-dir:A") +
                [{"frame": 18, "op": "save-session"}], state=state, source=target, index=index)
    assert set(saved["expandedDirectories"]) == {"A", "ZZ"}
    restored = run(exe, "restore_only_current_directory", state=state, restore=True)
    assert restored["expandedDirectories"] == ["ZZ"] and is_visible(restored, "result:Item050")
    assert not restored["directoryRevealPending"]
    config = json.loads(state.read_text(encoding="utf-8"))
    config["workspaces"][0]["list_panel_collapsed"] = True
    hidden_state = OUT / "hidden_reveal_session.json"
    hidden_state.write_text(json.dumps(config, ensure_ascii=False), encoding="utf-8")
    hidden = run(exe, "hidden_restore_pending_reveal", state=hidden_state, restore=True)
    assert hidden["directoryRevealPending"] and hidden["listPanelCollapsed"]
    shown = run(exe, "hidden_restore_revealed", hover_click(8, "list-panel-toggle"),
                state=hidden_state, restore=True)
    assert not shown["directoryRevealPending"] and is_visible(shown, "result:Item050")

    config["workspaces"][0]["list_panel_collapsed"] = False
    config["workspaces"][0].update(result_mode="query", search="One", executed_query="One")
    filtered_state = OUT / "filtered_reveal_session.json"
    filtered_state.write_text(json.dumps(config, ensure_ascii=False), encoding="utf-8")
    filtered = run(exe, "restore_clears_filter_and_reveals_current", state=filtered_state, restore=True)
    assert Path(filtered["current"]).resolve() == target.resolve()
    assert filtered["expandedDirectories"] == ["ZZ"] and filtered["listSelection"] >= 0
    assert is_visible(filtered, "result:Item050") and not filtered["directoryRevealPending"]

    config["workspaces"][0].update(result_mode="directory", search="", executed_query="", current=str(PREFABS / "Missing.prefab"))
    missing_state = OUT / "missing_reveal_session.json"
    missing_state.write_text(json.dumps(config, ensure_ascii=False), encoding="utf-8")
    missing = run(exe, "missing_file_collapsed", state=missing_state, restore=True)
    assert not missing["current"] and not missing["expandedDirectories"] and missing["listScroll"][0] == 0
    outside = OUT / "other_project/assets/Prefab/Outside.prefab"
    write_prefab(outside, "Outside")
    external = run(exe, "current_outside_root_collapsed", enter, source=outside)
    assert external["listSelection"] == -1 and not external["expandedDirectories"] and external["listScroll"][0] == 0


def navigation_tests(exe):
    from gui_workspace_tabs import key

    root = OUT / "navigation/assets/Prefab"
    order = [
        "A/Sub/Deep/PanelNested.prefab", "A/Sub/WidgetSub.prefab",
        "A/PanelA.prefab", "A/WidgetA.prefab", "A/OtherA.prefab",
        "B/PanelB.prefab", "B/WidgetB.prefab", "B/OtherB.prefab", "Root.prefab",
    ]
    matches = {"A/PanelA.prefab", "A/WidgetA.prefab", "B/PanelB.prefab"}
    for relative in order:
        write_prefab(root / relative, "ArrowNeedle" if relative in matches else Path(relative).stem)
    enter = hover_click(3, "list-view-directory")

    def check(name, source, actions, expected, expanded, index=None):
        report = run(exe, "navigation_" + name, actions, source=root / source if source else None,
                     root=root, index=index)
        assert Path(report["current"]).resolve() == (root / expected).resolve(), (name, report["current"])
        active = next(page for page in report["workspaces"] if page["id"] == report["activeWorkspace"])
        assert Path(active["results"][report["listSelection"]]).resolve() == (root / expected).resolve()
        assert set(report["expandedDirectories"]) == set(expanded), (name, report["expandedDirectories"])
        assert report["document"][2]["_string"] == ("ArrowNeedle" if expected in matches else Path(expected).stem)
        if report["listView"] == "directory":
            assert is_visible(report, "result:" + Path(expected).stem), name
        assert not report["directorySelection"] and not report["unsavedPopup"]
        return report

    # Every adjacent pair must work in both directions, regardless of global type sorting.
    for position, source in enumerate(order):
        ancestors = {"/".join(Path(source).parts[:i]) for i in range(1, len(Path(source).parts))}
        for direction, step in (("down", 1), ("up", -1)):
            expected = order[max(0, min(len(order) - 1, position + step))]
            expanded = ancestors | {"/".join(Path(expected).parts[:i]) for i in range(1, len(Path(expected).parts))}
            check(f"{position}_{direction}", source,
                  enter + hover_click(7, "result:" + Path(source).stem) + key(12, direction),
                  expected, expanded)

    check("hidden_current", "A/WidgetA.prefab", enter + hover_click(7, "result-dir:A") + key(12, "down"),
          "A/Sub/Deep/PanelNested.prefab", {"A", "A/Sub", "A/Sub/Deep"})
    for direction, expected, expanded in (("down", order[0], {"A", "A/Sub", "A/Sub/Deep"}),
                                           ("up", order[-1], set())):
        check("no_selection_" + direction, None, enter + hover_click(7, "search-query") + key(12, direction),
              expected, expanded)
    check("search_focus_tree", "A/PanelA.prefab", enter + hover_click(7, "search-query") + key(12, "down"),
          "A/WidgetA.prefab", {"A"})
    check("search_focus_flat", "A/PanelA.prefab", hover_click(7, "search-query") + key(12, "down"),
          "A/Sub/Deep/PanelNested.prefab", set())
    check("keep_unrelated_expansion", "A/OtherA.prefab",
          enter + hover_click(7, "result-dir:A/Sub") + hover_click(11, "result:OtherA") + key(16, "down"),
          "B/PanelB.prefab", {"A", "A/Sub", "B"})

    index = OUT / "navigation.pbi"
    build_index(index, root)
    search = enter + [{"frame": 7, "op": "search", "query": "ArrowNeedle"}] + hover_click(11, "search-query")
    filtered = check("filtered", "A/PanelA.prefab", search + key(15, "down"), "A/WidgetA.prefab", {"A"}, index)
    active = next(page for page in filtered["workspaces"] if page["id"] == filtered["activeWorkspace"])
    assert {Path(p).relative_to(root).as_posix() for p in active["results"]} == matches
    check("filtered_cross_directory", "A/PanelA.prefab", search + key(15, "down") + key(19, "down"),
          "B/PanelB.prefab", {"A", "B"}, index)
    empty = run(exe, "navigation_empty", enter + [{"frame": 7, "op": "search", "query": "NoArrowMatchesAnywhere"}] +
                hover_click(11, "search-query") + key(15, "down") + key(19, "up"),
                source=root / "A/PanelA.prefab", root=root, index=index)
    assert empty["listSelection"] == -1 and Path(empty["current"]) == root / "A/PanelA.prefab"


def arrow_scroll_tests(exe):
    from gui_workspace_tabs import key

    root = OUT / "arrow_scroll/assets/Prefab"
    for folder, prefix in (("A", "Item"), ("Z/Deep", "Nested")):
        for i in range(90):
            write_prefab(root / folder / f"{prefix}{i:03}.prefab", f"{prefix}{i:03}")
    write_prefab(root / "Tail.prefab", "Tail")

    def viewport(report):
        controls = report["controls"]
        bounds = controls["results-tree" if report["listView"] == "directory" else "results-table"]
        top = bounds[1]
        if report["listView"] == "flat":
            top = max(top, controls["results-header"][3])
        return top, bounds[3]

    def check(report, expected, edge=None):
        assert Path(report["current"]).stem == expected, report["current"]
        active = next(page for page in report["workspaces"] if page["id"] == report["activeWorkspace"])
        assert Path(active["results"][report["listSelection"]]).stem == expected
        row = report["controls"].get("result-text:" + expected, report["controls"]["result:" + expected])
        top, bottom = viewport(report)
        assert top - 1 <= row[1] < row[3] <= bottom + 1, (expected, row, top, bottom)
        height = row[3] - row[1]
        if edge == "up":
            assert row[1] - top < height, (expected, "not at top", row, top)
        elif edge == "down":
            assert bottom - row[3] < height, (expected, "not at bottom", row, bottom)
        assert not report.get("listEnsureVisiblePending", 0)
        assert not report["listScrollPending"] and not report["directoryRevealPending"]

    for scale in (1, 1.5, 2):
        for directory in (True, False):
            suffix = f"{'tree' if directory else 'flat'}_{scale}"
            enter = hover_click(3, "list-view-directory") if directory else []
            setup = enter + [{"frame": 10, "op": "list-scroll", "results": 600 * scale}]

            def scenario(name, actions, source="A/Item050.prefab"):
                return run(exe, "arrow_scroll_" + suffix + "_" + name, actions,
                           source=root / source, root=root, scale=scale, frames=36)

            baseline = scenario("baseline", setup)
            top, bottom = viewport(baseline)
            prefix = "result-text:Item" if directory else "result:Item"
            visible = sorted(int(name[len(prefix):]) for name, row in baseline["controls"].items()
                             if name.startswith(prefix) and top <= row[1] < row[3] <= bottom)
            assert len(visible) >= 4, (suffix, visible)
            middle = visible[len(visible) // 2]
            focus = setup + hover_click(14, f"result:Item{middle:03}")
            inside = scenario("inside", focus + key(19, "down") + key(23, "up"))
            check(inside, f"Item{middle:03}")
            assert inside["listScroll"][0] == baseline["listScroll"][0], suffix
            search = scenario("search_focus", focus + hover_click(19, "search-query") + key(24, "down"))
            check(search, f"Item{middle + 1:03}")
            assert search["listScroll"][0] == baseline["listScroll"][0], suffix

            for direction, start, step in (("up", visible[0], -1), ("down", visible[-1], 1)):
                actions = setup + hover_click(14, f"result:Item{start:03}") + key(19, direction)
                crossed = scenario(direction, actions)
                check(crossed, f"Item{start + step:03}", direction)
                assert (crossed["listScroll"][0] - baseline["listScroll"][0]) * step > 0, suffix
                returned = scenario(direction + "_return", actions + key(25, "down" if step < 0 else "up"))
                check(returned, f"Item{start:03}")
                assert returned["listScroll"][0] == crossed["listScroll"][0], suffix

            if directory:
                enter = hover_click(3, "list-view-directory") + hover_click(7, "search-query")
                for name, source, direction, expected, expanded in (
                    ("expand_next", "A/Item089.prefab", "down", "Nested000", {"A", "Z", "Z/Deep"}),
                    ("expand_previous", "Z/Deep/Nested000.prefab", "up", "Item089", {"A", "Z", "Z/Deep"}),
                    ("expand_end", "Tail.prefab", "up", "Nested089", {"Z", "Z/Deep"}),
                ):
                    report = scenario(name, enter + key(12, direction), source)
                    check(report, expected, "down")
                    assert set(report["expandedDirectories"]) == expanded, (name, report["expandedDirectories"])

    dirty = hover_click(3, "list-view-directory") + hover_click(7, "search-query") + [
        {"frame": 9, "op": "set", "id": 2, "path": "/_string", "value": "Unsaved"},
    ] + key(12, "down")
    waiting = run(exe, "arrow_scroll_unsaved_wait", dirty, source=root / "A/Item089.prefab", root=root)
    assert waiting["unsavedPopup"] and waiting["listEnsureVisiblePending"] == 2
    cancelled = run(exe, "arrow_scroll_unsaved_cancel", dirty + hover_click(20, "confirm-cancel"),
                    source=root / "A/Item089.prefab", root=root)
    assert not cancelled["unsavedPopup"] and not cancelled["listEnsureVisiblePending"]
    assert Path(cancelled["current"]).stem == "Item089" and cancelled["dirty"]
    assert cancelled["listScroll"] == waiting["listScroll"]
    discarded = run(exe, "arrow_scroll_unsaved_discard", dirty + hover_click(20, "confirm-discard"),
                    source=root / "A/Item089.prefab", root=root)
    check(discarded, "Nested000", "down")
    assert not discarded["unsavedPopup"] and not discarded["dirty"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor_debug.exe")
    args = parser.parse_args()
    if OUT.exists():
        assert OUT.resolve().is_relative_to((ROOT / "tests/out").resolve())
        shutil.rmtree(OUT)
    for relative, text in [
        ("Root.prefab", "Root"),
        ("A/One.prefab", "One"),
        ("A/Sub/Two.prefab", "Two"),
        ("A/Sub/Deep/DeepFile.prefab", "DeepFile"),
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
    assert not tree["expandedDirectories"] and not tree["directoryRevealPending"]
    assert "result-dir:A" in tree["controls"] and "result-dir:A/Sub" not in tree["controls"]

    collapsed = run(args.exe, "tree_collapsed", tree_actions + hover_click(8, "result-dir:A") +
                    hover_click(12, "result-dir:A"))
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
    saved = run(args.exe, "tree_saved", tree_actions + hover_click(8, "result-dir:A") +
                hover_click(12, "result-dir:A") + [
        {"frame": 18, "op": "save-session"},
    ], state=state)
    assert saved["listView"] == "directory" and "A" not in saved["expandedDirectories"]
    restored = run(args.exe, "tree_restored", state=state, restore=True)
    assert restored["listView"] == "directory"
    assert "A" not in restored["expandedDirectories"]
    assert "results-tree" in restored["controls"]
    interaction_tests(args.exe, hover_click(2, "list-view-directory") + hover_click(5, "result-dir:A"))
    initialization_tests(args.exe)
    navigation_tests(args.exe)
    arrow_scroll_tests(args.exe)
    print("All list view scenarios passed; screenshots and reports:", OUT)


if __name__ == "__main__":
    main()
