"""Restore-tab loading, cancellation, parity and isolated latency measurements.

Every GUI process uses an isolated state/clipboard. Real-state benchmarking only
reads the referenced prefabs and uses a copy of the supplied state. Screenshot
mode uses Present(0): its timings measure application scheduling, not scanout.
"""
import argparse
import copy
import hashlib
import json
import math
from pathlib import Path
import statistics
import subprocess
import time
import uuid

from PIL import Image
from gui_inspector_edit import fixture, node, label, ref
from gui_list_view import hover_click

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests/out/gui_workspace_loading"
BASELINE = ROOT / "tests/out/tab_loading_baseline"


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def pages(report):
    return {page["id"]: page for page in report["workspaces"]}


def ready(frame, tab=None):
    return {"frame": frame, "op": "wait-workspace-ready", **({"tab": tab} if tab is not None else {})}


def activate(frame, tab):
    return {"frame": frame, "op": "activate-tab", "tab": tab}


def state_for(root, paths, active=1):
    return {"version": 2, "active_workspace": active,
            "workspaces": [{"id": i + 1, "prefab_root": str(root), "current": str(path) if path else "",
                            "index_path": "", "result_mode": "directory", "zoom": 1, "pan": [0, 0]}
                           for i, path in enumerate(paths)]}


def make_fixtures():
    prefabs = OUT / "isolated_project/assets/Prefab"
    prefabs.mkdir(parents=True, exist_ok=True)
    first, second = prefabs / "First.prefab", prefabs / "Second.prefab"
    a, b = fixture(), fixture()
    for doc, text in [(a, "First"), (b, "LoadingNeedle_768195")]:
        doc[1]["_components"] = [ref(2)]
        doc[2]["_string"] = doc[2]["_N$string"] = text
    write(first, a); write(second, b)
    large = prefabs / "Large.prefab"
    textures = prefabs.parent / "Textures"
    textures.mkdir(parents=True, exist_ok=True)
    data = [{"__type__": "cc.Prefab", "data": ref(1)}, node("Large")]
    data[1]["_contentSize"] = {"width": 1600, "height": 900}
    for i in range(128):
        texture_id = str(uuid.uuid5(uuid.NAMESPACE_URL, f"tab-loading-texture-{i}"))
        sprite_id = str(uuid.uuid5(uuid.NAMESPACE_URL, f"tab-loading-sprite-{i}"))
        image = textures / f"image_{i:03d}.png"
        Image.new("RGBA", (512, 512), ((i * 47) % 256, (i * 83) % 256, (i * 109) % 256, 255)).save(image)
        write(image.with_suffix(".png.meta"), {"uuid": texture_id, "importer": "texture", "type": "sprite",
              "subMetas": {image.stem: {"uuid": sprite_id, "importer": "sprite-frame", "rawTextureUuid": texture_id,
                           "width": 512, "height": 512, "rawWidth": 512, "rawHeight": 512,
                           "trimX": 0, "trimY": 0, "rotated": False}}})
        n = len(data)
        child = node(f"Card{i:03d}", parent=1, components=(n + 1, n + 2))
        child["_contentSize"] = {"width": 90, "height": 90}
        child["_trs"]["array"][0] = (i % 16) * 95 - 720
        child["_trs"]["array"][1] = 350 - (i // 16) * 100
        data[1]["_children"].append(ref(n))
        data.extend([child, {"__type__": "cc.Sprite", "node": ref(n), "_enabled": True,
                            "_spriteFrame": {"__uuid__": sprite_id}, "_sizeMode": 0, "_type": 0,
                            "_srcBlendFactor": 770, "_dstBlendFactor": 771}, label(n, f"Card {i:03d}")])
    write(large, data)
    for i in range(300):
        write(prefabs / f"List_{i:03d}.prefab", [{"__type__": "cc.Prefab", "data": ref(1)}, node(f"List{i:03d}")])
    empty = OUT / "empty_project/assets/Prefab"
    empty.mkdir(parents=True, exist_ok=True)
    return prefabs, first, second, large, empty


class Runner:
    def __init__(self, exe):
        self.exe = exe.resolve()
        self.binary_sha256 = sha(self.exe)
        self.results = []

    def run(self, name, state, actions=(), frames=18, extra=(), expected_code=0, *, auto_index=False):
        folder = OUT / name
        folder.mkdir(parents=True, exist_ok=True)
        write(folder / "state.json", copy.deepcopy(state))
        write(folder / "actions.json", list(actions))
        report_file = folder / "report.json"
        report_file.unlink(missing_ok=True)
        command = [str(self.exe), "--ui-scale", "1", "--state-file", str(folder / "state.json"),
                   "--node-clipboard-file", str(folder / "node_clipboard.json"), "--shot", str(folder / "screen.png"),
                   "--shot-frames", str(frames), "--edit-script", str(folder / "actions.json"),
                   "--edit-report", str(report_file), *extra]
        if not auto_index:
            command.append("--no-auto-index")
        start = time.perf_counter()
        process = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=100)
        elapsed = (time.perf_counter() - start) * 1000
        (folder / "process.log").write_bytes(process.stdout + process.stderr)
        entry = {"name": name, "returncode": process.returncode, "wallMs": elapsed, "binarySha256": self.binary_sha256}
        self.results.append(entry)
        write(OUT / "runs.json", self.results)
        assert process.returncode == expected_code and report_file.exists(), (entry, str(folder / "process.log"))
        report = json.loads(report_file.read_text(encoding="utf-8"))
        errors = [event for event in report.get("events", []) if event.get("error")]
        assert not errors, (name, errors)
        print("PASS", name, f"wall={elapsed:.1f}ms", flush=True)
        return report


def functional_tests(runner, assets):
    root, first, second, large, empty = assets
    state = state_for(root, [first, second, None])
    immediate = runner.run("cold_switch", state, [activate(1, 2), ready(2), ready(3, 3)])
    assert immediate["activeWorkspace"] == 2 and pages(immediate)[2]["ready"]
    assert Path(immediate["current"]) == second
    assert any(row["workspace"] == 2 and row["phase"] == "feedback" for row in immediate["workspaceSwitches"])
    assert {"document", "directory-search", "layout", "resources", "decode-raster", "gpu-upload-render"}.issubset(
        {row["phase"] for row in immediate["workspaceLoads"] if row["workspace"] == 2})
    assert immediate["workspaceLoadBytes"] == 0

    selected_state = copy.deepcopy(state)
    selected_state["workspaces"][1].update(selected=8, inspector=True)
    selected = runner.run("selected_node_stays_asynchronous", selected_state,
                          [ready(1, 2), activate(2, 2), ready(3, 3)], frames=64)
    assert selected["selected"] == 8 and pages(selected)[2]["ready"]
    assert pages(selected)[2]["synchronousRenders"] == 0

    warmed = runner.run("prewarm_without_activation", state, [ready(1, 2), ready(2, 3)])
    assert warmed["activeWorkspace"] == 1 and all(page["ready"] for page in pages(warmed).values())
    warm_switch = runner.run("warm_switch", state, [ready(1, 2), ready(2, 3), activate(3, 2), activate(5, 3), activate(7, 1)])
    assert all(page["ready"] for page in pages(warm_switch).values())

    large_state = state_for(root, [first, large, second])
    closed = runner.run("close_pending_background", large_state,
                        [{"frame": 1, "op": "close-tab", "tab": 2}, ready(3, 3)])
    assert 2 not in pages(closed) and len(pages(closed)) == 2
    assert closed["workspaceLoadBytes"] == 0
    switched = runner.run("rapid_switch_requests", large_state,
                          [activate(1, 2), activate(1, 3), activate(1, 1), ready(2, 2), ready(3, 3)])
    assert switched["activeWorkspace"] == 1 and all(page["ready"] for page in pages(switched).values())

    shared_state = state_for(root, [first, first, second])
    before = sha(first)
    shared = runner.run("shared_document_changed_during_preparation", shared_state,
                        [{"frame": 1, "op": "set", "id": 2, "path": "/_string", "value": "Live revision"},
                         ready(2, 2), activate(3, 2), ready(4, 3)])
    a, b = pages(shared)[1], pages(shared)[2]
    assert a["document"][2]["_string"] == b["document"][2]["_string"] == "Live revision"
    assert a["document_revision"] == b["document_revision"] == b["rendered_revision"]
    assert a["dirty"] and b["dirty"] and sha(first) == before
    assert a["image_hash"] == b["image_hash"]
    assert b["synchronousRenders"] == 0

    changing = root / "Changing.prefab"
    old_disk = json.loads(large.read_text(encoding="utf-8"))
    old_disk[1]["_name"] = "BeforeDiskEdit"
    write(changing, old_disk)
    new_disk = copy.deepcopy(old_disk)
    new_disk[1]["_name"] = "AfterDiskEdit"
    changed_disk = runner.run("disk_file_changed_during_preparation", state_for(root, [first, changing]),
                             [{"frame": 1, "op": "wait", "ms": 30},
                              {"frame": 1, "op": "external-write", "path": str(changing), "document": new_disk},
                              ready(2, 2), activate(3, 2)], frames=40)
    assert pages(changed_disk)[2]["document"][1]["_name"] == "AfterDiskEdit"
    assert not pages(changed_disk)[2]["dirty"] and pages(changed_disk)[2]["synchronousRenders"] == 0
    changing.unlink()

    guide_state = state_for(root, [first])
    guide_state["workspaces"][0].update(horizontal_guides=[111], vertical_guides=[222], guides_visible=False)
    guided = runner.run("new_shared_view_binds_guides", guide_state,
                        [{"frame": 2, "op": "new-tab", "path": str(first)}, ready(3)])
    assert all(page["horizontal_guides"] == [111] and page["vertical_guides"] == [222]
               and page["guides_visible"] is False for page in pages(guided).values())
    assert pages(guided)[2]["synchronousRenders"] == 0

    reference_image = OUT / "isolated_reference.png"
    Image.new("RGBA", (90, 60), (22, 103, 244, 255)).save(reference_image)
    reference_actions = [{"frame": 2, "op": "reference-file-choice", "path": str(reference_image)}]
    reference_actions += hover_click(4, "node:1", button=1) + hover_click(9, "node-create-reference")
    reference_actions += [{"frame": 15, "op": "new-tab", "path": str(first)}, ready(16)]
    reference_state = state_for(root, [first])
    reference_new = runner.run("new_view_keeps_reference_images_private", reference_state, reference_actions, frames=40)
    assert reference_new["activeWorkspace"] == 2 and not reference_new["temporaryReferences"]
    assert pages(reference_new)[2]["synchronousRenders"] == 0
    reference_old = runner.run("original_view_retains_reference_image", reference_state,
                              reference_actions + [activate(20, 1)], frames=40)
    assert reference_old["activeWorkspace"] == 1 and len(reference_old["temporaryReferences"]) == 1
    assert reference_old["temporaryReferences"][0]["path"] == str(reference_image)
    assert not reference_old["dirty"]

    invalidated = runner.run("resource_generation_changed", large_state,
                             [{"frame": 1, "op": "workspace-load-invalidate"}, ready(2, 2), ready(3, 3), activate(4, 2)])
    assert all(page["ready"] for page in pages(invalidated).values())
    assert invalidated["workspaceLoadBytes"] == 0 and not pages(invalidated)[2]["loadError"]

    missing = root / "Missing.prefab"
    missing.unlink(missing_ok=True)
    missing_state = state_for(root, [first, missing])
    failed = runner.run("missing_file", missing_state, [{"frame": 1, "op": "wait", "ms": 150}], frames=8)
    assert pages(failed)[2]["loadStatus"] == "failed" and pages(failed)[2]["loadError"]
    assert not pages(failed)[2]["ready"]
    repaired = json.loads(second.read_text(encoding="utf-8"))
    retry = runner.run("missing_file_retry", missing_state,
                       [{"frame": 1, "op": "wait", "ms": 150},
                        {"frame": 2, "op": "external-write", "path": str(missing), "document": repaired},
                        {"frame": 2, "op": "retry-workspace-load", "tab": 2}, ready(3, 2), activate(4, 2)])
    assert pages(retry)[2]["ready"] and not pages(retry)[2]["loadError"]
    assert pages(retry)[2]["loadGeneration"] >= 2
    missing.unlink()  # Retry fixture must not duplicate Second in subsequent index checks.

    empty_state = copy.deepcopy(state)
    empty_state["workspaces"][2]["prefab_root"] = str(empty)
    empty_page = runner.run("empty_directory", empty_state, [ready(1, 3), activate(2, 3)])
    assert pages(empty_page)[3]["ready"] and not pages(empty_page)[3]["results"] and not empty_page["current"]

    hidden_state = copy.deepcopy(state)
    hidden_state["workspaces"][1].update(hidden=[8], forced_visible=[6], zoom=1.75, pan=[12, -4])
    background = runner.run("visibility_async", hidden_state, [activate(1, 2), ready(2)])
    hidden_state["active_workspace"] = 2
    foreground = runner.run("visibility_foreground", hidden_state)
    assert background["imageHash"] == foreground["imageHash"]
    original_exe = BASELINE / "vk_ui_editor_debug.exe"
    if original_exe.exists():
        original = Runner(original_exe).run("visibility_original_binary", hidden_state)
        assert background["imageHash"] == original["imageHash"]
    assert background["zoom"] == 1.75 and background["pan"] == [12, -4]
    cpu = runner.run("cpu_fallback", state, [activate(1, 2), ready(2)], extra=["--preview-renderer", "cpu"])
    assert cpu["renderer"] == "cpu" and pages(cpu)[2]["ready"]

    index = OUT / "search.pbi"
    process = subprocess.run([str(ROOT / "prefab_preview_c++.exe"), "search", "--build-index",
                              "--prefab-root", str(root), "--out", str(index)], cwd=ROOT,
                             capture_output=True, timeout=60)
    (OUT / "build_index.log").write_bytes(process.stdout + process.stderr)
    assert process.returncode == 0, str(OUT / "build_index.log")
    # Old sessions must show all prefabs even when a tree was displaying filtered
    # results. Include a newly copied file absent from the saved search index.
    copied = root / "dx/PanelGooseDuckIdentityPop.prefab"
    write(copied, json.loads(first.read_text(encoding="utf-8")))
    search_keys = ("search", "executed_query", "structure", "function", "similar_source")
    old_searches = [
        dict(result_mode="query", structure="滚动区"),
        dict(result_mode="query", search="Unsubmitted draft", executed_query="LoadingNeedle_768195"),
        dict(result_mode="sprite", search="image_000", executed_query="image_000"),
        dict(result_mode="similar", similar_source=str(first)),
        dict(result_mode="query", function="按钮"),
    ]
    search_state = state_for(root, [first, second, first, second, first])
    for i, page in enumerate(search_state["workspaces"]):
        page.update(index_path=str(index), index_explicit=True, **old_searches[i])
        page.update(list_view="directory" if i % 2 == 0 else "flat")
    searched = runner.run("restart_discards_all_search_modes", search_state,
                          [ready(i, i) for i in range(1, 6)] + [activate(7, 2), activate(9, 1)])
    assert searched["activeWorkspace"] == 1 and Path(searched["current"]) == first
    assert [page["id"] for page in searched["workspaces"]] == [1, 2, 3, 4, 5]
    expected_paths = set(root.rglob("*.prefab"))
    for before, after in zip(search_state["workspaces"], searched["workspaces"]):
        assert after["ready"] and after["result_mode"] == "directory"
        assert not any(after.get(key) for key in search_keys)
        assert {Path(path) for path in after["results"]} == expected_paths
        assert after["current"] == before["current"] and after["list_view"] == before["list_view"]

    # An unavailable background document keeps its pending restore record. Saving
    # before it can load must not persist that record's obsolete search state.
    pending = OUT / "pending_project/assets/Prefab/Pending.prefab"
    pending.unlink(missing_ok=True)
    pending_state = state_for(root, [first, pending])
    pending_state["workspaces"][1].update(old_searches[0], prefab_root=str(pending.parent), list_view="directory")
    saved_pending = runner.run("save_unloaded_search_page", pending_state,
                               [{"frame": 1, "op": "save-session"}], frames=2)
    assert not pages(saved_pending)[2]["ready"]
    on_disk = json.loads((OUT / "save_unloaded_search_page/state.json").read_text(encoding="utf-8"))
    assert on_disk["workspaces"][1]["current"] == str(pending)
    for page in on_disk["workspaces"]:
        assert page["result_mode"] == "directory" and not any(page.get(key) for key in search_keys)
    write(pending, json.loads(first.read_text(encoding="utf-8")))
    restarted = runner.run("restart_previously_unloaded_page", on_disk, [ready(1, 2), activate(2, 2)])
    assert pages(restarted)[2]["ready"] and Path(restarted["current"]) == pending
    assert pages(restarted)[2]["list_view"] == "directory"
    assert {Path(path) for path in pages(restarted)[2]["results"]} == {pending}
    assert not any(pages(restarted)[2].get(key) for key in search_keys)
    copied.unlink()

    # A fresh project key prevents a pre-existing user cache from making this a
    # no-op. The new page and directory watcher schedule the index automatically.
    auto_root = OUT / "auto_index_project" / uuid.uuid4().hex / "assets/Prefab"
    auto_source = auto_root / "Automatic.prefab"
    write(auto_source, json.loads(first.read_text(encoding="utf-8")))
    auto_indexed = runner.run("new_project_automatically_indexes", state_for(root, [first]),
                             [{"frame": 1, "op": "workspace-auto-index", "enabled": True},
                              {"frame": 2, "op": "new-tab", "path": str(auto_source), "root": str(auto_root)},
                              ready(3), {"frame": 4, "op": "wait-workspace-index"}], frames=16)
    indexed_page = pages(auto_indexed)[2]
    assert indexed_page["ready"] and indexed_page["prefab_root"] == str(auto_root)
    generated_index = Path(indexed_page["index_path"])
    assert generated_index.is_file() and generated_index.stat().st_size > 0
    assert any("重建完成" in line for line in indexed_page["log"]), indexed_page["log"]

    exiting = runner.run("exit_with_pending_worker", large_state, [{"frame": 1, "op": "close"}], frames=4)
    assert not exiting["running"]


def percentile(values, p=95):
    if not values:
        return None
    values = sorted(values)
    pos = (len(values) - 1) * p / 100
    low = math.floor(pos)
    return values[low] + (values[min(low + 1, len(values) - 1)] - values[low]) * (pos - low)


def benchmark(runner, name, state, repeats, baseline_file=None):
    ids = [page["id"] for page in state["workspaces"]]
    initial = state["active_workspace"]
    other = [i for i in ids if i != initial]
    reports = []
    warm_feedback, warm_visible, cold_feedback = [], [], []
    for iteration in range(repeats):
        actions = [activate(1, other[0]), ready(2)]
        actions += [ready(3 + n, tab) for n, tab in enumerate(ids)]
        # Reset to the initial page; all following switches are guaranteed warm.
        start = 4 + len(ids)
        actions.append(activate(start, initial))
        sequence = []
        current = initial
        for n in range(24):
            target = ids[(ids.index(current) + 1) % len(ids)]
            sequence.append(activate(start + 2 + n * 2, target)); current = target
        actions.extend(sequence)
        report = runner.run(f"benchmark_{name}_{iteration}", state, actions, frames=start + 52)
        assert all(page["ready"] for page in pages(report).values()), (name, pages(report))
        switches = report["workspaceSwitches"]
        feedback = [row["ms"] for row in switches if row["phase"] == "feedback"]
        visible = [row["ms"] for row in switches if row["phase"] == "visible"]
        assert len(feedback) >= 25 and len(visible) >= 25, switches
        cold_feedback.append(feedback[0]); warm_feedback.extend(feedback[1:]); warm_visible.extend(visible[1:])
        reports.append({"firstFrameMs": report["firstFrameMs"], "coldFeedbackMs": feedback[0],
                        "coldVisibleMs": visible[0], "frameP95Ms": percentile([row["ms"] if isinstance(row, dict) else row for row in report["workspaceFrames"]]),
                        "loads": report["workspaceLoads"], "loadBytes": report["workspaceLoadBytes"]})
    first_frame = statistics.median(item["firstFrameMs"] for item in reports)
    baseline_first = None
    if baseline_file and baseline_file.exists():
        baseline = json.loads(baseline_file.read_text(encoding="utf-8"))
        startup = [item["firstFrameMs"] for item in baseline if item["case"] in ("startup", "large_startup")]
        baseline_first = statistics.median(startup) if startup else None
    summary = {"binarySha256": runner.binary_sha256, "runs": reports, "samplesWarm": len(warm_visible), "firstFrameMedianMs": first_frame,
               "baselineFirstFrameMedianMs": baseline_first, "firstFrameRatio": first_frame / baseline_first if baseline_first else None,
               "coldFeedbackP95Ms": percentile(cold_feedback), "warmFeedbackP95Ms": percentile(warm_feedback),
               "warmVisibleP95Ms": percentile(warm_visible),
               "measurement": "Present(0) screenshot-loop scheduling; disk caches not forcibly flushed; P95 cold uses only repeat-count samples"}
    summary["withinTargets"] = summary["coldFeedbackP95Ms"] <= 50 and summary["warmFeedbackP95Ms"] <= 50 and summary["warmVisibleP95Ms"] <= 50
    if baseline_first is not None:
        summary["withinTargets"] &= first_frame <= baseline_first * 1.1
    write(OUT / f"benchmark_{name}_summary.json", summary)
    return summary


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--prepare-only", action="store_true")
    parser.add_argument("--benchmark", action="store_true")
    parser.add_argument("--benchmark-only", action="store_true")
    parser.add_argument("--real-state", type=Path)
    parser.add_argument("--baseline", type=Path, default=BASELINE)
    parser.add_argument("--repeats", type=int, default=3)
    args = parser.parse_args()
    assets = make_fixtures()
    write(OUT / "fixture_state.json", state_for(assets[0], [assets[1], assets[3], None]))
    if args.prepare_only:
        print("Prepared fixtures:", OUT)
        return
    runner = Runner(args.exe)
    if not args.benchmark_only:
        functional_tests(runner, assets)
    summaries = {}
    if args.benchmark or args.benchmark_only:
        large_state_file = args.baseline / "large_session.original.json"
        large_state = json.loads(large_state_file.read_text(encoding="utf-8")) if large_state_file.exists() else state_for(assets[0], [assets[1], assets[3], None])
        summaries["large"] = benchmark(runner, "large", large_state, args.repeats, args.baseline / "large_results.json")
        if args.real_state:
            state_before = args.real_state.read_bytes()
            real_state = json.loads(state_before)
            source_hashes = {Path(page["current"]): sha(Path(page["current"])) for page in real_state["workspaces"] if page.get("current")}
            summaries["real"] = benchmark(runner, "real", real_state, args.repeats, args.baseline / "results.json")
            assert args.real_state.read_bytes() == state_before
            assert all(sha(path) == value for path, value in source_hashes.items())
        write(OUT / "performance_summary.json", summaries)
        assert all(value["withinTargets"] for value in summaries.values()), summaries
    print("Workspace loading checks passed; artifacts:", OUT)


if __name__ == "__main__":
    main()
