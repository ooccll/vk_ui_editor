"""Live prefab directory synchronization, using isolated files and predicate waits.

File operations deliberately bypass editor refresh commands. The screenshot loop
keeps rendering while wait-directory-refresh waits for observable list contents;
frame numbers sequence inputs and never substitute for filesystem timing.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import time
import uuid

from gui_inspector_edit import fixture, text_edit, widget_fixture
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_directory_refresh"
NEEDLE = "DirectoryRefreshNeedle_482691"


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def document(text="Original"):
    value = fixture()
    value[2]["_string"] = value[2]["_N$string"] = text
    return value


def action(frame, op, **values):
    return {"frame": frame, "op": op, **values}


def wait(frame, contains=(), excludes=(), tab=None, count=None, idle=False):
    result = action(frame, "wait-directory-refresh", contains=list(map(str, contains)),
                    excludes=list(map(str, excludes)))
    if tab is not None:
        result["tab"] = tab
    if count is not None:
        result["expectedCount"] = count
    if idle:
        result["idle"] = True
    return result


def checkpoint(frame):
    return action(frame, "directory-checkpoint")


def checkpoints(report):
    return [event for event in report["events"] if event["op"] == "directory-checkpoint"]


def pages(report):
    return {page["id"]: page for page in report["workspaces"]}


def paths(page):
    return {Path(value).resolve() for value in page["results"]}


def selected(page):
    index = page.get("listSelection", page.get("list_selection", -1))
    return Path(page["results"][index]).resolve() if index >= 0 else None


def build_index(root, index):
    process = subprocess.run([str(ROOT / "prefab_preview_c++.exe"), "search", "--build-index",
                              "--prefab-root", str(root), "--out", str(index)], cwd=ROOT,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
    assert process.returncode == 0, process.stdout.decode("utf-8", errors="replace")


class Runner:
    def __init__(self, exe):
        self.exe = exe.resolve()
        self.folder = OUT / uuid.uuid4().hex[:12]
        self.runs = []

    def project(self, name, fillers=0):
        root = self.folder / name / "中文工程/assets/Prefab"
        for relative in ("Middle.prefab", "A/Existing.prefab", "B/Other.prefab"):
            write(root / relative, document())
        (root / "New/Sub").mkdir(parents=True)
        for i in range(fillers):
            write(root / f"A/Item{i:03}.prefab", document())
        return root, root / "Middle.prefab"

    def run(self, name, root, source, actions, *, state=None, auto_index=False,
            index=None, frames=None, startup=False):
        folder = self.folder / name
        folder.mkdir(parents=True, exist_ok=True)
        actions = sorted(actions, key=lambda row: row["frame"])
        write(folder / "actions.json", actions)
        report = folder / "report.json"
        command = [str(self.exe), "--ui-scale", "1", "--shot", str(folder / "screen.png"),
                   "--shot-frames", str(frames or max(row["frame"] for row in actions) + 8),
                   "--edit-script", str(folder / "actions.json"), "--edit-report", str(report),
                   "--node-clipboard-file", str(folder / "node_clipboard.json")]
        if state is None:
            command += ["--no-state", "--prefab-root", str(root), "--open", str(source)]
        else:
            write(folder / "state.json", state)
            command += ["--state-file", str(folder / "state.json")]
        if not auto_index:
            command.append("--no-auto-index")
        if startup:
            command.append("--startup-shot")
        if index:
            command += ["--index", str(index)]
        start = time.perf_counter()
        result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=100)
        (folder / "process.log").write_bytes(result.stdout)
        assert result.returncode == 0 and report.exists(), (name, result.returncode, str(folder / "process.log"))
        data = json.loads(report.read_text(encoding="utf-8"))
        errors = [event for event in data["events"] if event.get("error")]
        assert not errors, (name, errors)
        self.runs.append({"name": name, "wallMs": round((time.perf_counter() - start) * 1000, 1),
                          "checkpoints": checkpoints(data)})
        write(self.folder / "runs.json", self.runs)
        print("PASS", name, flush=True)
        return data


def crud_and_shared_pages(runner):
    root, source = runner.project("crud")
    created, copied = root / "AAA.prefab", root / "New/Sub/复制文件.prefab"
    renamed = copied.with_name("改名.prefab")
    moved_dir = root / "Moved"
    before_disk = source.read_bytes()
    state = {"version": 2, "active_workspace": 1, "workspaces": [
        {"id": i, "prefab_root": str(root), "current": str(source), "result_mode": "directory"}
        for i in (1, 2)]}
    actions = [wait(1, [source], count=3, idle=True), action(2, "wait-workspace-ready", tab=2),
               action(4, "set", id=2, path="/_string", value="Unsaved local edit"), checkpoint(6),
               action(7, "external-write", path=str(created), document=document("Created")),
               action(7, "external-copy", source=str(source), path=str(copied)),
               wait(8, [source, created, copied], count=5), wait(9, [created, copied], tab=2, count=5),
               checkpoint(10), action(11, "external-rename", source=str(copied), path=str(renamed)),
               wait(12, [renamed], [copied], count=5), checkpoint(13),
               action(14, "external-rename", source=str(root / "New"), path=str(moved_dir)),
               wait(15, [moved_dir / "Sub/改名.prefab"], [renamed], count=5), checkpoint(16),
               action(17, "external-remove", path=str(created)),
               wait(18, excludes=[created], count=4), checkpoint(19),
               action(20, "external-remove", path=str(source)),
               wait(21, excludes=[source], count=3), wait(22, excludes=[source], tab=2, count=3),
               checkpoint(23)]
    report = runner.run("crud", root, source, actions, state=state)
    samples = checkpoints(report)
    assert len(samples) == 6
    for sample in samples[:-1]:
        assert selected(pages(sample)[1]) == source.resolve(), sample
    for page in pages(samples[-1]).values():
        assert selected(page) is None and Path(page["current"]) == source and page["dirty"]
    for page in pages(report).values():
        assert page["dirty"] and page["document"][2]["_string"] == "Unsaved local edit"
        assert Path(page["current"]) == source and page["canUndo"]
    assert not source.exists() and json.loads(before_disk)[2]["_string"] == "Original"


def batch_and_view_state(runner):
    root, source = runner.project("batch", fillers=90)
    additions = [root / f"New/Sub/Batch{i:03}.prefab" for i in range(64)]
    actions = [wait(1, [source], count=93, idle=True), *hover_click(5, "list-view-directory"),
               *hover_click(9, "result-dir:B"), *hover_click(13, "result-dir:A"),
               action(17, "list-scroll", results=240), checkpoint(20)]
    actions += [action(21, "external-copy", source=str(source), path=str(path)) for path in additions]
    actions += [wait(22, additions, count=157), checkpoint(25)]
    report = runner.run("batch", root, source, actions)
    before, after = checkpoints(report)
    a, b = pages(before)[1], pages(after)[1]
    # Clicking a folder now selects that folder without replacing the open document.
    assert selected(a) is None and selected(b) is None
    assert a["directorySelection"] == b["directorySelection"] == "A"
    assert a["expandedDirectories"] == b["expandedDirectories"]
    assert "A" in b["expandedDirectories"] and "B" in b["expandedDirectories"]
    assert abs(a["listScroll"] - b["listScroll"]) < 1 and a["listScroll"] > 0
    assert after["scans"] - before["scans"] <= 2, ("batch was not coalesced", before, after)
    assert Path(report["current"]) == source and not report["dirty"]


def open_context_menu_keeps_target(runner):
    root, source = runner.project("context_target")
    added = root / "AAA.prefab"
    report = runner.run("context_target", root, source, [wait(1, idle=True),
        *hover_click(4, "list-view-directory"), *hover_click(8, "result:Middle", button=1),
        action(11, "external-write", path=str(added), document=document()),
        wait(12, [added], count=4), *hover_click(16, "result-menu-copy-name")])
    assert report["clipboard"] == "Middle", "automatic insertion changed the context menu target"
    assert Path(report["current"]) == source and selected(pages(report)[1]) == source.resolve()


def save_flows(runner):
    root, source = runner.project("first_save")
    target = root / "首次保存.prefab"
    report = runner.run("first_save", root, source, [wait(1, idle=True), action(3, "new-prefab"),
        action(6, "save-dialog", path=str(target)), action(7, "save"),
        wait(8, [target], tab=1, count=4), wait(9, [target], count=4), checkpoint(11)])
    assert target.exists() and Path(report["current"]) == target and not report["dirty"]
    assert all(target.resolve() in paths(page) for page in pages(report).values())

    root, source = runner.project("save_node")
    write(source, widget_fixture())
    target = root / "Hidden.prefab"
    actions = [wait(1, idle=True), action(2, "inspect", id=1), action(8, "save-dialog", path=str(target)),
               *hover_click(5, "back"), *hover_click(9, "node-arrow:1"),
               *hover_click(15, "node:6", button=1), *hover_click(20, "node-save-prefab"),
               wait(23, [target], tab=1, count=4), wait(24, [target], count=4)]
    report = runner.run("save_node", root, source, actions)
    assert target.exists() and len(pages(report)) == 1 and Path(report["current"]) == source
    page = pages(report)[1]
    assert target.resolve() in paths(page) and selected(page) == source.resolve()


def search_and_draft(runner):
    root, source = runner.project("search_draft")
    write(source, document(NEEDLE))
    added = root / "New/Sub/Added.prefab"
    index = root.parents[2] / "search-index.json"
    build_index(root, index)
    actions = [action(0, "workspace-auto-index", enabled=True),
               wait(1, [source], idle=True), action(2, "wait-workspace-index"),
               action(3, "search", query=NEEDLE), wait(4, [source], count=1),
               *hover_click(7, "search-query"), *text_edit(9, "search-query", "Unsubmitted draft", enter=False),
               checkpoint(16), action(17, "external-write", path=str(added), document=document(NEEDLE)),
               wait(18, [source, added], count=2), checkpoint(21)]
    report = runner.run("search_draft", root, source, actions, auto_index=True, index=index)
    page = pages(report)[1]
    assert page["search"] == "Unsubmitted draft" and page["executed_query"] == NEEDLE
    assert paths(page) == {source.resolve(), added.resolve()} and Path(report["current"]) == source


def disabled_index(runner):
    root, source = runner.project("disabled_index")
    write(source, document(NEEDLE))
    index = root.parents[2] / "existing-index.json"
    build_index(root, index)
    before = hashlib.sha256(index.read_bytes()).hexdigest()
    added = root / "Added.prefab"
    report = runner.run("disabled_index", root, source, [wait(1, idle=True),
        action(3, "external-write", path=str(added), document=document(NEEDLE)),
        wait(4, [added], count=4), checkpoint(7)], index=index)
    assert added.resolve() in paths(pages(report)[1])
    assert hashlib.sha256(index.read_bytes()).hexdigest() == before, "--no-auto-index was ignored"


def missing_index_is_built(runner):
    root, source = runner.project("missing_index")
    write(source, document(NEEDLE))
    index = root.parents[2] / "initially-missing.pbi"
    assert not index.exists()
    report = runner.run("missing_index", root, source, [
        action(0, "workspace-auto-index", enabled=True), wait(1, [source], idle=True),
        action(2, "wait-workspace-index"), action(3, "search", query=NEEDLE),
        wait(4, [source], count=1), checkpoint(7)], auto_index=True, index=index)
    assert index.exists() and paths(pages(report)[1]) == {source.resolve()}


def explicit_index_outputs(runner):
    root, source = runner.project("explicit_outputs")
    legacy = root.parents[2] / "shared.json"
    shared = legacy.with_suffix(".pbi")
    separate = legacy.with_name("separate.pbi")
    build_index(root, legacy)
    state = {"version": 2, "active_workspace": 1, "workspaces": [
        {"id": i, "prefab_root": str(root), "current": str(source),
         "index_path": str(index), "index_explicit": True}
        for i, index in enumerate((legacy, shared, separate), 1)]}
    actions = [wait(1, [source], idle=True), action(2, "wait-workspace-ready", tab=2),
               action(3, "wait-workspace-ready", tab=3), wait(4, [source], tab=3, idle=True)]
    report = runner.run("explicit_outputs", root, source, actions, state=state, auto_index=True, startup=True)
    # All three tabs share one directory revision. Two spellings resolve to the
    # same writable PBIX, while the third tab needs its own output.
    started = [Path(line.split("→ ", 1)[1]) for page in report["workspaces"] for line in page["log"]
               if line.startswith(("开始检查搜索索引（后台）", "开始重建索引（后台）"))]
    assert sorted(started) == sorted((shared, separate)), started
    by_id = pages(report)
    assert [Path(by_id[i]["index_path"]) for i in (1, 2, 3)] == [shared, shared, separate]
    for index in (shared, separate):
        with index.open("rb") as stream:
            assert stream.read(4) == b"PBIX", index


def switching_roots_and_resume(runner):
    root, source = runner.project("switch_root")
    other, other_source = runner.project("other_root")
    old_added, new_added = root / "OldAdded.prefab", other / "NewAdded.prefab"
    report = runner.run("switch_root", root, source, [wait(1, idle=True),
        action(3, "external-write", path=str(old_added), document=document()),
        action(3, "directory", path=str(other)),
        action(4, "external-write", path=str(new_added), document=document()),
        wait(5, [other_source, new_added], [source, old_added], count=4), checkpoint(8)])
    assert paths(pages(report)[1]) == {path.resolve() for path in other.rglob("*.prefab")}
    assert Path(report["current"]) == source, "changing the root unexpectedly opened another prefab"

    root, source = runner.project("resume")
    added = root / "Resume.prefab"
    report = runner.run("resume", root, source, [wait(1, idle=True), checkpoint(3),
        action(4, "external-write", path=str(added), document=document()),
        action(4, "directory-resume"), wait(5, [added], count=4), checkpoint(8)])
    before, after = checkpoints(report)
    assert after["scans"] > before["scans"] and added.resolve() in paths(pages(report)[1])


def unavailable_root_recovers(runner):
    root, source = runner.project("root_recovery")
    held = root.with_name("PrefabTemporarilyUnavailable")
    added = root / "Recovered.prefab"
    failed = wait(6, [source], count=3)
    failed["failedScans"] = 1
    report = runner.run("root_recovery", root, source, [wait(1, idle=True),
        action(3, "set", id=2, path="/_string", value="Keep during outage"), checkpoint(4),
        action(5, "external-rename", source=str(root), path=str(held)),
        action(5, "directory-resume"), failed, checkpoint(7),
        action(8, "external-rename", source=str(held), path=str(root)),
        action(8, "external-write", path=str(added), document=document()),
        wait(9, [source, added], count=4), checkpoint(12)])
    before, unavailable, recovered = checkpoints(report)
    assert paths(pages(before)[1]) == paths(pages(unavailable)[1])
    assert unavailable["failedScans"] >= 1 and recovered["scans"] > before["scans"]
    assert report["dirty"] and report["document"][2]["_string"] == "Keep during outage"
    assert Path(report["current"]) == source and selected(pages(recovered)[1]) == source.resolve()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    runner = Runner(parser.parse_args().exe)
    for scenario in (crud_and_shared_pages, batch_and_view_state, open_context_menu_keeps_target, save_flows,
                     search_and_draft, disabled_index, missing_index_is_built, explicit_index_outputs,
                     switching_roots_and_resume, unavailable_root_recovers):
        scenario(runner)
    print("All directory refresh GUI checks passed:", runner.folder, flush=True)


if __name__ == "__main__":
    main()
