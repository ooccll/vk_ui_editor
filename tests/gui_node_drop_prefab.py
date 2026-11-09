"""Node-tree to prefab-directory drops through held mouse input and real file writes."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import uuid

import gui_inspector_edit as ui
from gui_list_view import hover_click
from gui_node_move import fixture, hover
from gui_node_multiselect import choose
from gui_node_save_prefab import deny_replace
from gui_workspace_tabs import key


def action(frame, op, **values):
    return dict(frame=frame, op=op, **values)


def drag(target, frame=18, node=6, y=0.5, release=True):
    moves = [hover(frame - 1, f"node:{node}"), action(frame, "click", target=f"node:{node}")]
    moves += [hover(frame + offset, target, y) for offset in range(1, 5)]
    if release:
        moves.append(action(frame + 5, "release", target=target, y=y))
    return moves


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")


class Runner:
    def __init__(self, exe):
        self.exe = exe.resolve()
        self.out = ui.ROOT / "tests/out/gui_node_drop_prefab" / uuid.uuid4().hex[:12]
        self.names = []

    def project(self, name, data=None, fillers=0):
        root = self.out / name / "中文工程/assets/Prefab"
        for relative in ("Working.prefab", "目标/Existing.prefab", "目标/子目录/Other.prefab"):
            write(root / relative, fixture() if data is None else data)
        for i in range(fillers):
            write(root / f"目标/Item{i:03}.prefab", fixture())
        return root

    def run(self, name, root, actions, *, saved=None, scale=1, flat=False, frames=65, index=None,
            filtered=False, expected_current=None):
        folder = root.parents[2]
        source = root / "Working.prefab"
        original = source.read_bytes()
        prefix = hover_click(3, "back")
        if not flat:
            prefix += hover_click(8, "list-view-directory")
        suffix = []
        if saved:
            # Saving a node keeps the source prefab in the current tab.  Wait
            # for the directory refresh, then checkpoint the unchanged source
            # document and its list selection.
            suffix = [action(45, "wait-directory-refresh", tab=1, contains=[str(saved)]),
                      action(48, "tree-checkpoint")]
        script = sorted(prefix + list(actions) + suffix, key=lambda a: a["frame"])
        write(folder / "actions.json", script)
        env = dict(os.environ, PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR=str(folder / "bridge"),
                   PREFAB_AI_DISABLE_DISCOVERY="1")
        command = [str(self.exe), "--no-state", "--no-auto-index", "--prefab-root", str(root),
                   "--open", str(source), "--inspect-node", "8", "--ui-scale", str(scale),
                   "--shot", str(folder / "screen.png"), "--shot-frames", str(frames),
                   "--edit-script", str(folder / "actions.json"), "--edit-report", str(folder / "report.json"),
                   "--node-clipboard-file", str(folder / "clipboard.json")]
        if index:
            command += ["--index", str(index)]
        process = subprocess.run(command, cwd=ui.ROOT, env=env, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, timeout=90)
        (folder / "process.log").write_bytes(process.stdout)
        assert process.returncode == 0, (name, process.returncode, str(folder / "process.log"))
        result = json.loads((folder / "report.json").read_text(encoding="utf-8"))
        errors = [e for e in result["events"] if e.get("error")]
        assert not errors, (name, errors)
        assert source.read_bytes() == original, name + ": source file changed"
        if saved:
            assert saved.exists(), name + ": output missing"
            current = source if expected_current is None else expected_current
            assert Path(result["current"]).resolve() == current.resolve(), result["current"]
            assert len(result["workspaces"]) == 1
            page = result["workspaces"][0]
            selected_index = page.get("list_selection", -1)
            assert selected_index >= 0 and Path(page["results"][selected_index]).resolve() == current.resolve(), \
                (name, page.get("list_selection"), current)
            checkpoint = next(e for e in result["events"] if e["op"] == "tree-checkpoint")
            assert checkpoint["document"] == json.loads(original) and not checkpoint["dirty"], name
            exported = json.loads(saved.read_text(encoding="utf-8"))
            assert exported[0]["__type__"] == "cc.Prefab" and exported[0]["data"] == {"__id__": 1}
            assert exported[1]["_parent"] is None
            child = exported[1]["_children"][0]["__id__"]
            assert exported[child]["_name"] == "Nested" and exported[child]["_parent"] == {"__id__": 1}
            component = exported[1]["_components"][0]["__id__"]
            assert exported[component]["node"] == {"__id__": 1}
        self.names.append(name)
        print("PASS", name, flush=True)
        return result


def feedback_checkpoint(frame, label):
    return action(frame, "list-feedback-checkpoint", label=label)


def feedback_snapshots(report):
    return {e["label"]: e for e in report["events"] if e["op"] == "list-feedback-checkpoint"}


def path_key(path):
    return path.resolve().as_posix().lower()


def assert_feedback_visible(snapshot, path):
    flash = snapshot["flash"]
    assert flash["path"] == path_key(path) and flash["started"] >= 0, flash
    assert 0 <= flash["alpha"] <= .30 and snapshot["ensureVisibleFrames"] == 0, snapshot
    row = snapshot["controls"]["result-path:" + path_key(path)]
    viewport = snapshot["controls"]["results-viewport"]
    assert viewport[1] <= row[1] < row[3] <= viewport[3], (row, viewport)


def feedback_cases(runner):
    root = runner.project("feedback_visual")
    saved = root / "目标/Branch.prefab"
    report = runner.run("feedback_visual", root, drag("result-dir:目标") + [action(30, "wait", ms=250),
                        hover(32, "preview-view"), feedback_checkpoint(35, "visible")], frames=36)
    assert saved.exists()
    assert_feedback_visible(feedback_snapshots(report)["visible"], saved)
    assert report["prefabDropFlash"]["alpha"] > .01

    # Keep the drop directory well away from either list boundary, with enough
    # trailing rows that opening it never clamps the previous scroll position.
    for scale in (1, 1.5, 2):
        for expanded in (False, True):
            name = f"feedback_visible_{scale}_{expanded}"
            root = runner.project(name)
            for i in range(30):
                (root / f"A{i:02}").mkdir()
                (root / f"终点{i:02}").mkdir()
            baseline = runner.run(name + "_layout", root, [], scale=scale, frames=17)
            controls = baseline["controls"]
            position = baseline["listScroll"][0] + controls["result-dir:目标"][1] - controls["results-viewport"][1] - 90 * scale
            setup = [action(12, "list-scroll", results=position)]
            if expanded:
                setup += hover_click(15, "result-dir:目标")
            saved = root / "目标/Branch.prefab"
            report = runner.run(name, root, setup + [feedback_checkpoint(18, "before")] +
                                drag("result-dir:目标", frame=20) + [feedback_checkpoint(34, "after"),
                                action(52, "wait", ms=2000), feedback_checkpoint(56, "expired")],
                                saved=saved, scale=scale)
            snapshots = feedback_snapshots(report)
            before, after = snapshots["before"], snapshots["after"]
            assert before["nodeSelection"] == after["nodeSelection"] and before["current"] == after["current"]
            assert before["scroll"] > 0 and before["scroll"] == after["scroll"], (before["scroll"], after["scroll"])
            assert before["controls"]["result-dir:目标"] == after["controls"]["result-dir:目标"]
            assert "目标" in after["expandedDirectories"]
            assert_feedback_visible(after, saved)
            assert not snapshots["expired"]["flash"]["path"]

        # Sorting places the new file after many children. The directory header
        # is initially visible but the file requires a bottom-edge reveal.
        name = f"feedback_below_{scale}"
        data = fixture()
        data[6]["_name"] = "ZZZ_New"
        root = runner.project(name, data, fillers=80)
        saved = root / "目标/ZZZ_New.prefab"
        report = runner.run(name, root, [feedback_checkpoint(17, "before")] + drag("result-dir:目标") +
                            [feedback_checkpoint(34, "after")], saved=saved, scale=scale)
        before, after = (feedback_snapshots(report)[key] for key in ("before", "after"))
        assert_feedback_visible(after, saved)
        row = after["controls"]["result-path:" + path_key(saved)]
        viewport = after["controls"]["results-viewport"]
        assert after["scroll"] > before["scroll"]
        assert 0 <= viewport[3] - row[3] <= 16 * scale, (row, viewport)

        name = f"feedback_above_{scale}"
        root = runner.project(name, fillers=80)
        opened = hover_click(13, "result-dir:目标")
        baseline = runner.run(name + "_layout", root, opened, scale=scale, frames=19)
        controls = baseline["controls"]
        position = baseline["listScroll"][0] + controls["result:Item070"][1] - controls["results-viewport"][1] - 90 * scale
        saved = root / "目标/Branch.prefab"
        report = runner.run(name, root, opened + [action(16, "list-scroll", results=position),
                            feedback_checkpoint(19, "before")] + drag("result:Item070", frame=21) +
                            [feedback_checkpoint(35, "after")], saved=saved, scale=scale)
        before, after = (feedback_snapshots(report)[key] for key in ("before", "after"))
        assert_feedback_visible(after, saved)
        row = after["controls"]["result-path:" + path_key(saved)]
        viewport = after["controls"]["results-viewport"]
        assert after["scroll"] < before["scroll"]
        assert 0 <= row[1] - viewport[1] <= 16 * scale, (row, viewport)

        for edge in ("top", "bottom"):
            name = f"feedback_partial_{edge}_{scale}"
            root = runner.project(name, fillers=10)
            for i in range(60):
                (root / f"A{i:02}").mkdir()
                (root / f"终点{i:02}").mkdir()
            saved = root / "目标/Branch.prefab"
            write(saved, fixture())
            # Put the directory on screen before clicking to expand it.
            baseline = runner.run(name + "_layout", root, [], scale=scale, frames=17)
            controls = baseline["controls"]
            directory_scroll = baseline["listScroll"][0] + controls["result-dir:目标"][1] - controls["results-viewport"][1] - 90 * scale
            opened = [action(12, "list-scroll", results=directory_scroll)] + hover_click(15, "result-dir:目标")
            baseline = runner.run(name + "_opened", root, opened, scale=scale, frames=19)
            controls = baseline["controls"]
            row = controls["result:Branch"]
            viewport = controls["results-viewport"]
            position = baseline["listScroll"][0] + (row[1] + row[3]) / 2 - viewport[1 if edge == "top" else 3]
            target = "result:Item001" if edge == "top" else "result-dir:目标"
            report = runner.run(name, root, opened + [action(17, "list-scroll", results=position),
                                action(18, "save-dialog", path=str(saved), overwrite=True),
                                feedback_checkpoint(20, "before")] + drag(target, frame=22) +
                                [feedback_checkpoint(36, "after")], saved=saved, scale=scale)
            before, after = (feedback_snapshots(report)[key] for key in ("before", "after"))
            row = before["controls"]["result:Branch"]
            boundary = before["controls"]["results-viewport"][1 if edge == "top" else 3]
            assert row[1] < boundary < row[3], (row, boundary)
            assert_feedback_visible(after, saved)
            assert 0 < abs(after["scroll"] - before["scroll"]) <= row[3] - row[1] + 16 * scale

    root = runner.project("feedback_empty")
    (root / "空目录").mkdir()
    saved = root / "空目录/Branch.prefab"
    report = runner.run("feedback_empty", root, drag("result-dir:空目录") + [feedback_checkpoint(34, "after")], saved=saved)
    assert "空目录" in report["expandedDirectories"]
    assert_feedback_visible(feedback_snapshots(report)["after"], saved)

    root = runner.project("feedback_latest")
    write(root / "同名/Branch.prefab", fixture())
    saved = root / "目标/Branch.prefab"
    report = runner.run("feedback_latest", root, drag("result-dir:目标") + [feedback_checkpoint(32, "first")] +
                        drag("result-dir:目标", frame=35, node=16) + [feedback_checkpoint(49, "second")], saved=saved)
    snapshots = feedback_snapshots(report)
    assert_feedback_visible(snapshots["first"], saved)
    assert_feedback_visible(snapshots["second"], root / "目标/Last.prefab")
    assert snapshots["second"]["flash"]["started"] > snapshots["first"]["flash"]["started"]

    root = runner.project("feedback_refresh")
    saved = root / "目标/Branch.prefab"
    other = root / "AAA.prefab"
    report = runner.run("feedback_refresh", root, drag("result-dir:目标") + [feedback_checkpoint(30, "first"),
                        action(32, "external-copy", source=str(root / "Working.prefab"), path=str(other)),
                        action(33, "wait-directory-refresh", tab=1, contains=[str(other)]),
                        feedback_checkpoint(36, "refreshed"), action(50, "wait", ms=2000),
                        feedback_checkpoint(54, "expired")], saved=saved)
    snapshots = feedback_snapshots(report)
    assert_feedback_visible(snapshots["first"], saved)
    # Background refresh may take longer than the effect. It must never restart it.
    assert snapshots["refreshed"]["flash"]["started"] in (-1, snapshots["first"]["flash"]["started"])
    assert not snapshots["expired"]["flash"]["path"]

    root = runner.project("feedback_deleted")
    saved = root / "目标/Branch.prefab"
    report = runner.run("feedback_deleted", root, drag("result-dir:目标") + [feedback_checkpoint(30, "first"),
                        action(32, "external-remove", path=str(saved)),
                        action(33, "wait-directory-refresh", tab=1, excludes=[str(saved)]),
                        feedback_checkpoint(36, "removed")])
    snapshots = feedback_snapshots(report)
    assert_feedback_visible(snapshots["first"], saved)
    assert not snapshots["removed"]["flash"]["path"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--feedback-only", action="store_true")
    args = parser.parse_args()
    runner = Runner(args.exe)
    feedback_cases(runner)
    if args.feedback_only:
        print(f"All {len(runner.names)} drop feedback GUI checks passed. {runner.out}")
        return

    for name, target, relative, setup, y in (
        ("directory", "result-dir:目标", "目标", [], .5),
        ("file_row", "result:Existing", "目标", hover_click(13, "result-dir:目标"), .5),
        ("nested_directory", "result-dir:目标/子目录", "目标/子目录", hover_click(13, "result-dir:目标"), .5),
        ("root_blank", "results-tree", "", [], .8),
    ):
        root = runner.project(name)
        runner.run(name, root, setup + drag(target, y=y), saved=root / relative / "Branch.prefab")

    for scale in (1.5, 2):
        name = f"scale_{scale}"
        root = runner.project(name)
        runner.run(name, root, drag("result-dir:目标"), saved=root / "目标/Branch.prefab", scale=scale)

    data = fixture()
    data[6]["_name"] = "中文/控件:* ."
    root = runner.project("chinese_sanitized", data)
    runner.run("chinese_sanitized", root, drag("result-dir:目标"), saved=root / "目标/中文_控件__.prefab")

    root = runner.project("multi_selection")
    runner.run("multi_selection", root, choose(13, 6) + choose(19, 16, "ctrl") + drag("result-dir:目标", frame=28),
               saved=root / "目标/Branch.prefab")
    assert not (root / "目标/Last.prefab").exists()

    for mode in ("rename", "overwrite", "cancel", "opened", "locked"):
        name = "collision_" + mode
        root = runner.project(name)
        existing = root / "目标/Branch.prefab"
        write(existing, fixture())
        before = existing.read_bytes()
        target = root / "目标/Renamed.prefab" if mode == "rename" else existing
        choice = action(12, "save-dialog", path="" if mode == "cancel" else str(target), overwrite=True)
        setup = []
        if mode == "opened":
            setup = [action(10, "new-tab", path=str(existing)), action(11, "wait-workspace-ready"),
                     action(13, "activate-tab", tab=1), action(14, "wait-workspace-ready")]
        actions = setup + [choice] + drag("result-dir:目标")
        if mode == "locked":
            with deny_replace(existing):
                report = runner.run(name, root, actions)
            assert report["saveErrorPopup"] and "目标文件正被其他程序占用" in report["saveError"]
        else:
            report = runner.run(name, root, actions, saved=target if mode in ("rename", "overwrite") else None)
        if mode != "overwrite":
            assert existing.read_bytes() == before, name
        if mode == "opened":
            assert report["saveErrorPopup"] and "已在工具中打开" in report["saveError"]
        if mode == "cancel":
            assert len(report["workspaces"]) == 1 and not report["saveErrorPopup"]
        if mode in ("cancel", "opened", "locked"):
            assert not report["prefabDropFlash"]["path"]

    for name, extra, flat in (
        ("escape", key(21, "escape"), False),
        ("source_invalidated", choose(13, 6) + key(21, "del"), False),
        ("switch_tab", [], False),
        ("flat_disabled", [], True),
        ("outside_cancel", [], False),
        ("focus_lost", [action(21, "focus-event", focused=False), action(25, "focus-event", focused=True)], False),
        ("ai_busy", [action(14, "ai-test-begin")], False),
    ):
        root = runner.project(name)
        target = "result:Working" if flat else "preview-view" if name == "outside_cancel" else "result-dir:目标"
        moves = drag(target) + extra
        if name == "switch_tab":
            moves = drag(target, release=False) + [action(21, "new-tab", path=str(root / "Working.prefab")),
                                                    action(26, "release", target="preview-view")]
        report = runner.run(name, root, moves, flat=flat)
        assert not list(root.rglob("Branch.prefab")), name
        assert not report["nodeTree"]["dragActive"], name
        if name == "source_invalidated":
            assert report["document"][6] is None
        if name == "ai_busy":
            assert next(e for e in report["events"] if e["op"] == "ai-test-begin")["started"]

    root = runner.project("invalid_draft")
    report = runner.run("invalid_draft", root, hover_click(12, "inspector-toggle") +
                        ui.text_edit(17, "8:/_opacity", "999", enter=False) + drag("result-dir:目标", frame=30))
    assert not list(root.rglob("Branch.prefab")) and report["drafts"]
    assert report["saveErrorPopup"] and "无效属性" in report["saveError"]

    from PIL import Image
    root = runner.project("temporary_reference")
    reference = root.parents[2] / "Reference.png"
    Image.new("RGBA", (32, 32), (20, 100, 200, 160)).save(reference)
    report = runner.run("temporary_reference", root, [action(11, "reference-file-choice", path=str(reference))] +
                        hover_click(13, "node:8", button=1) + hover_click(18, "node-create-reference") +
                        drag("result-dir:目标", frame=28, node=-2))
    assert len(report["temporaryReferences"]) == 1 and not (root / "目标/Reference.prefab").exists()
    assert len(report["workspaces"]) == 1 and report["document"] == fixture()

    root = runner.project("hover_feedback")
    report = runner.run("hover_feedback", root, drag("result-dir:目标", release=False), frames=26)
    assert report["nodeTree"]["dragActive"] and not list(root.rglob("Branch.prefab"))

    root = runner.project("deleted_directory")
    report = runner.run("deleted_directory", root, drag("result-dir:目标") + [
        action(21, "external-rename", source=str(root / "目标"), path=str(root / "Moved"))])
    assert not list(root.rglob("Branch.prefab"))

    root = runner.project("hover_expand")
    report = runner.run("hover_expand", root, drag("result-dir:目标", release=False) + [
        action(23, "wait", ms=650), hover(24, "result-dir:目标"),
        action(28, "release", target="preview-view")])
    assert "目标" in report["expandedDirectories"] and "result:Existing" in report["controls"]
    assert not list(root.rglob("Branch.prefab"))

    root = runner.project("edge_scroll", fillers=80)
    moves = hover_click(13, "result-dir:目标") + drag("results-tree", y=.98, release=False)
    moves += [a for frame in range(23, 48) for a in (action(frame, "wait", ms=16), hover(frame, "results-tree", .98))]
    report = runner.run("edge_scroll", root, moves + [action(49, "release", target="preview-view")])
    assert report["listScroll"][0] > 0 and not list(root.rglob("Branch.prefab"))

    # Search paths are relative to the index root (assets), not the current list root (Prefab).
    root = runner.project("index_root_differs")
    index = root.parents[2] / "index.json"
    process = subprocess.run([str(ui.ROOT / "prefab_preview_c++.exe"), "search", "--build-index",
                              "--prefab-root", str(root.parent), "--out", str(index)],
                             cwd=ui.ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert process.returncode == 0, process.stdout.decode("utf-8", errors="replace")
    runner.run("index_root_differs", root, [action(12, "search", query="Existing"),
               action(13, "wait-workspace-ready")] + hover_click(18, "node-arrow:1") + drag("result-dir:Prefab/目标", frame=25),
               saved=root / "目标/Branch.prefab", index=index, filtered=True,
               expected_current=root / "目标/Existing.prefab")

    write(runner.out / "runs.json", runner.names)
    print(f"All {len(runner.names)} node drop prefab GUI checks passed. {runner.out}")


if __name__ == "__main__":
    main()
