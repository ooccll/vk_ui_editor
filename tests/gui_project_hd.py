"""Open isolated legacy and HD projects through the real GUI and resource watcher."""

import argparse
from copy import deepcopy
import json
import os
from pathlib import Path
import subprocess
import uuid

from PIL import Image

from gui_atlas_tools import junction
from gui_external_atlas_sync import layout
from gui_inspector_edit import label, node, ref, tree_rename
from gui_list_view import hover_click
from gui_resource_refresh import ROOT, NEW_SPRITE, SPRITE, TEXTURE, action, wait, write
from gui_workspace_loading import activate, pages, ready
from gui_workspace_tabs import click, key


PROJECT = {"engine": "cocos-creator-js", "version": "2.4.9", "name": "Shared Name",
           "id": "40000000-0000-4000-8000-000000000001"}
LEGACY_COLOR = (255, 0, 0, 255)
HD_COLOR = (0, 0, 255, 255)
UPDATED_COLOR = (0, 255, 0, 255)


def document(project, missing_font=False, name="Shared"):
    path = project / "assets/Prefab" / (name + ".prefab")
    components = (2, 3) if missing_font else (2,)
    data = [{"__type__": "cc.Prefab", "data": ref(1)}, node(name, components=components),
            {"__type__": "cc.Sprite", "node": ref(1), "_enabled": True,
             "_spriteFrame": {"__uuid__": SPRITE}, "_type": 0, "_sizeMode": 0,
             "_isTrimmedMode": True}]
    if missing_font:
        data.append({**label(1, "HD"), "_isSystemFontUsed": False,
                     "_N$file": {"__uuid__": "60000000-0000-4000-8000-000000000001"}})
    write(path, data)
    return path


def sprite_frame():
    return {"uuid": SPRITE, "rawTextureUuid": TEXTURE, "importer": "sprite-frame",
            "trimX": 0, "trimY": 0, "width": 32, "height": 32,
            "rawWidth": 32, "rawHeight": 32, "rotated": False}


def legacy_project(folder):
    project = folder / "tools/CocosCreator/project"
    write(project / "project.json", PROJECT)
    prefab = document(project)
    texture = folder / "client/mui/Texture/Shared.png"
    write(texture.with_suffix(".png.meta"), {"uuid": TEXTURE, "importer": "texture", "type": "sprite",
                                           "subMetas": {"Shared": sprite_frame()}})
    Image.new("RGBA", (32, 32), LEGACY_COLOR).save(texture)
    return prefab


def hd_project(folder):
    container = folder / "Tools/CocosCreator"
    project = container / "project_hd"
    write(project / "project.json", {**PROJECT, "ui_solution": "hd"})
    write(project / "settings/creator-luacpp-support.json", {"path": "../../../JX3Native/ui"})
    (container / "project_mb").mkdir()
    prefab = document(project, missing_font=True)
    resources = folder / "JX3Native/ui"
    for name in ("UIAtlas", "Texture", "Fonts", "Particle", "Video"):
        target = resources / name
        target.mkdir(parents=True)
        junction(project / "assets" / name, target)

    png = resources / "UIAtlas/Shared.png"
    Image.new("RGBA", (64, 32), HD_COLOR).save(png)
    png_meta = png.with_suffix(".png.meta")
    write(png_meta, {"uuid": TEXTURE, "importer": "texture", "type": "raw", "subMetas": {}})
    plist = png.with_suffix(".plist")
    plist_meta = png.with_suffix(".plist.meta")
    # Creator metadata intentionally predates a repack. Opening HD must not reimport it.
    layout(plist, added=True)
    write(plist_meta, {"uuid": "50000000-0000-4000-8000-000000000001", "rawTextureUuid": TEXTURE,
                       "importer": "texture-packer", "subMetas": {"Original": sprite_frame()}})
    return container, prefab, png, (plist, plist_meta, png_meta)


def run(exe, folder, options, actions, state=None, *, extra_env=None):
    folder.mkdir(parents=True, exist_ok=True)
    script, report = folder / "actions.json", folder / "report.json"
    write(script, actions)
    command = [str(exe), "--no-auto-index", "--game-font", "prefab",
               "--node-clipboard-file", str(folder / "clipboard.json"),
               "--shot", str(folder / "screen.png"), "--shot-frames", str(actions[-1]["frame"] + 10),
               "--edit-script", str(script), "--edit-report", str(report), *options]
    command += ["--state-file", str(state)] if state else ["--no-state"]
    env = {**os.environ, "PREFAB_TEST_DISABLE_SFX_WARMUP": "1",
           "PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR": str(folder / "bridge"), **(extra_env or {})}
    process = subprocess.run(command, cwd=ROOT, env=env, capture_output=True, timeout=100)
    log = folder / "process.log"
    log.write_bytes(process.stdout + process.stderr)
    assert process.returncode == 0 and report.is_file(), (process.returncode, log)
    return json.loads(report.read_text(encoding="utf-8"))


def assert_events(report):
    unexpected = [event for event in report["events"] if event["error"]]
    assert not unexpected, unexpected


def assert_open(page, prefab):
    assert page["ready"] and Path(page["current"]) == prefab, page
    assert Path(page["prefab_root"]) == prefab.parent, page


def assert_color(path, color, present=True):
    with Image.open(path) as image:
        colors = image.convert("RGBA").getcolors(maxcolors=4096)
        assert colors is not None, path
        assert any(rgba == color and count >= 256 for count, rgba in colors) == present, (path, color)


def snapshot(paths):
    return {path: (path.read_bytes(), path.stat().st_mtime_ns) for path in paths}


def open_and_refresh(exe, folder):
    container, prefab, png, sources = hd_project(folder / "HD")
    baseline = snapshot(sources)
    renamed_document = json.loads(prefab.read_text(encoding="utf-8"))
    renamed_document[1]["_name"] = "HD edited"
    edited_document = deepcopy(renamed_document)
    edited_document[2]["_enabled"] = False
    source_copy = folder / "updated.png"
    Image.new("RGBA", (80, 32), UPDATED_COLOR).save(source_copy)
    initial, updated = folder / "initial.png", folder / "updated-preview.png"
    edited = folder / "edited-preview.png"
    report = run(exe, folder / "file", ["--open", str(prefab), "--game-font", "beiwei",
                                       "--game-font-directory", str(folder / "missing-fonts")], [
        ready(1), wait(2, 1), action(4, "preview-save", path=str(initial)),
        action(5, "directory-checkpoint"),
        *tree_rename(6, "node:1", "HD edited"),
        action(17, "external-copy", source=str(source_copy), path=str(png)),
        wait(18, 2), action(20, "preview-save", path=str(updated)),
        action(21, "tree-checkpoint"), action(22, "directory-checkpoint"),
        action(24, "set", id=2, path="/_enabled", value=False),
        action(25, "wait-directory-refresh", document=edited_document),
        action(27, "preview-save", path=str(edited)),
        *key(29, "ctrl+z"), action(31, "wait-directory-refresh", document=renamed_document),
        *key(33, "ctrl+y"), action(35, "wait-directory-refresh", document=edited_document),
        *key(37, "ctrl+s"),
    ])
    assert_events(report)
    unsaved = next(event for event in report["events"] if event["op"] == "tree-checkpoint")
    assert unsaved["dirty"] and unsaved["document"][1]["_name"] == "HD edited", unsaved
    page = pages(report)[1]
    assert_open(page, prefab)
    assert not page["dirty"] and not page["saveError"], page
    assert report["ccreator"]["starts"] == 0, report["ccreator"]
    saved = json.loads(prefab.read_text(encoding="utf-8"))
    assert saved[1]["_name"] == "HD edited" and saved[2]["_enabled"] is False, saved
    assert any("[Font]" in line and "Shared" in line for line in report["log"]), report["log"]
    assert_color(initial, HD_COLOR)
    assert_color(updated, UPDATED_COLOR)
    assert_color(edited, UPDATED_COLOR, present=False)
    before, checkpoint = [event for event in report["events"] if event["op"] == "directory-checkpoint"]
    assert checkpoint["dxTextureBatches"] == before["dxTextureBatches"] + 1, checkpoint
    assert checkpoint["dxInventoryScans"] == before["dxInventoryScans"], checkpoint
    assert checkpoint["atlasMetaSyncs"] == 0, checkpoint
    assert baseline == snapshot(sources)
    print("PASS HD absolute file, tree rename, undo/redo, saved edits and live junction refresh")

    baseline = snapshot((prefab, *sources, png))
    report = run(exe, folder / "container", ["--prefab-root", str(container)], [
        action(1, "wait-directory-refresh", contains=[str(prefab)], expectedCount=1),
    ])
    assert_events(report)
    page = pages(report)[1]
    assert page["ready"] and Path(page["prefab_root"]) == prefab.parent, page
    assert [Path(path) for path in page["results"]] == [prefab], page
    assert baseline == snapshot((prefab, *sources, png))
    print("PASS Creator container opens the HD prefab directory")


def incremental_metadata(exe, folder):
    _, prefab, png, (_, plist_meta, _) = hd_project(folder / "DX")
    meta = json.loads(plist_meta.read_text(encoding="utf-8"))
    new_png = png.parent / "Added.png"
    new_meta = new_png.with_suffix(".png.meta")
    renamed = new_png.with_name("Renamed.png")
    renamed_meta = renamed.with_suffix(".png.meta")
    texture_id = "30000000-0000-4000-8000-000000000009"
    added = {"uuid": texture_id, "importer": "texture", "subMetas": {
        "Added": {**sprite_frame(), "uuid": NEW_SPRITE, "rawTextureUuid": texture_id}}}
    replacement = folder / "green.png"
    Image.new("RGBA", (32, 32), UPDATED_COLOR).save(replacement)
    # Unrelated metadata makes a one-file parse assertion meaningful.
    for i in range(64):
        write(png.parent / f"Unused{i}.json.meta", {"uuid": f"unused-{i}", "importer": "json"})
    updated = folder / "added.png"
    moved = folder / "moved.png"
    missing = folder / "missing.png"
    restored = folder / "restored.png"
    report = run(exe, folder / "run", ["--open", str(prefab)], [
        ready(1), wait(2, 1), action(3, "inspect", id=1),
        *click(6, "2:/_spriteFrame:choose"), wait(9, 1, "asset-choice:" + SPRITE),
        action(10, "directory-checkpoint"),
        action(11, "external-copy", source=str(replacement), path=str(new_png)),
        action(11, "external-write", path=str(new_meta), document=added), wait(12, 2),
        *click(15, "atlas-choice:all"), wait(18, 2, "asset-choice:" + NEW_SPRITE),
        *click(20, "asset-choice:" + NEW_SPRITE), *click(24, "reference-confirm"),
        action(27, "preview-save", path=str(updated)), action(28, "directory-checkpoint"),
        action(29, "external-rename", source=str(new_png), path=str(renamed)),
        action(29, "external-rename", source=str(new_meta), path=str(renamed_meta)),
        wait(30, 3), action(32, "preview-save", path=str(moved)),
        action(33, "external-write", path=str(renamed_meta), document={**added, "subMetas": {}}),
        wait(34, 4), action(36, "preview-save", path=str(missing)),
        action(37, "external-write", path=str(renamed_meta), document=added),
        wait(38, 5), action(40, "preview-save", path=str(restored)),
        action(41, "external-remove", path=str(renamed_meta)), wait(42, 6),
        action(44, "directory-checkpoint"),
        action(45, "external-write", path=str(renamed_meta), document="incomplete"),
        action(46, "wait-directory-refresh", dxErrors=1),
        action(48, "external-write", path=str(renamed_meta), document=added),
        wait(49, 7), action(51, "preview-save", path=str(folder / "repaired.png")),
        action(52, "directory-checkpoint"),
    ])
    assert_events(report)
    for path in (updated, moved, restored):
        assert_color(path, UPDATED_COLOR)
    assert_color(missing, UPDATED_COLOR, present=False)
    assert_color(folder / "repaired.png", UPDATED_COLOR)
    first, created, last, repaired = [e for e in report["events"] if e["op"] == "directory-checkpoint"]
    assert not repaired["dxErrors"] and repaired["dxInventoryScans"] == last["dxInventoryScans"]
    assert created["dxParsedMetas"] == first["dxParsedMetas"] + 1, created
    assert last["dxParsedMetas"] == first["dxParsedMetas"] + 4, last
    assert last["dxIndexBatches"] == first["dxIndexBatches"] + 5, last
    assert last["dxInventoryScans"] == first["dxInventoryScans"], last
    assert json.loads(plist_meta.read_text(encoding="utf-8")) == meta
    print("PASS DX open picker add, rename, subframe removal/restore and metadata deletion")


def batched_refresh(exe, folder):
    _, prefab, png, sources = hd_project(folder / "DX")
    nested = png.parent / "Batch"
    nested.mkdir()
    for file in (*sources, png):
        file.rename(nested / file.name)
    png = nested / png.name
    plist_meta = nested / sources[1].name
    image = Image.new("RGBA", (64, 32), HD_COLOR)
    image.paste(UPDATED_COLOR, (32, 0, 64, 32))
    image.save(png)
    meta = json.loads(plist_meta.read_text(encoding="utf-8"))
    changed = deepcopy(meta)
    changed["subMetas"]["Original"]["trimX"] = 32
    gate = folder / "refresh.gate"
    gate.touch()
    old, updated, moved = (folder / f"{name}.png" for name in ("during-refresh", "published", "moved"))
    batch = [action(5, "external-write", path=str(nested / f"{i}.json.meta"),
                    document={"uuid": f"batch-{i}", "importer": "json"}) for i in range(64)]
    state = folder / "state.json"
    try:
        report = run(exe, folder / "run", ["--open", str(prefab)], [
            ready(1), wait(2, 1), action(3, "directory-checkpoint"),
            *batch, action(5, "external-write", path=str(plist_meta), document={**meta, "subMetas": {}}),
            action(6, "wait-directory-refresh", dxPreparing=True),
            action(8, "preview-save", path=str(old)),
            action(9, "external-write", path=str(plist_meta), document=changed),
            action(10, "wait-directory-refresh", resourceEventsPending=True),
            action(12, "external-remove", path=str(gate)), wait(13, 2),
            action(15, "preview-save", path=str(updated)), action(16, "directory-checkpoint"),
            action(17, "external-rename", source=str(nested), path=str(nested.with_name("Moved"))),
            wait(18, 3), action(20, "preview-save", path=str(moved)),
            action(21, "directory-checkpoint"), action(22, "save-session"),
        ], state=state, extra_env={"PREFAB_TEST_DX_REFRESH_WAIT_FILE": str(gate.relative_to(ROOT))})
    finally:
        gate.unlink(missing_ok=True)
    assert_events(report)
    assert_color(old, HD_COLOR)
    assert_color(updated, UPDATED_COLOR)
    assert_color(moved, UPDATED_COLOR)
    first, grouped, fallback = [e for e in report["events"] if e["op"] == "directory-checkpoint"]
    assert grouped["dxDeferredBatches"] > first["dxDeferredBatches"], grouped
    assert grouped["resourceRefreshes"] == first["resourceRefreshes"] + 1, grouped
    assert grouped["dxParsedMetas"] == first["dxParsedMetas"] + 66, grouped
    assert grouped["dxInventoryScans"] == first["dxInventoryScans"], grouped
    assert fallback["dxInventoryScans"] > grouped["dxInventoryScans"], fallback
    warm = folder / "warm.png"
    report = run(exe, folder / "restart", ["--startup-shot"], [
        ready(1), wait(2, 0), action(4, "preview-save", path=str(warm)),
        action(6, "inspect", id=1), *click(9, "2:/_spriteFrame:choose"), wait(12, 0, "asset-choice:" + SPRITE),
    ], state=state)
    assert_events(report)
    assert_color(warm, UPDATED_COLOR)
    assert Path(report["picker"]["revealCurrent"]).parent.name == "Moved", report["picker"]
    assert any(row["phase"] == "asset-cache-validated" and not row["changed"]
               for row in report["workspaceLoads"]), report["workspaceLoads"]
    print("PASS DX batched writes keep old pixels, publish once, reconcile directory rename and reuse disk cache")


def mixed_session(exe, folder):
    old = legacy_project(folder / "Legacy")
    for name in ("UIAtlas", "UIAtlas2", "Texture"):
        (old.parent.parent / name).mkdir(exist_ok=True)
    (folder / "Legacy/client/mui/UIAtlas2").mkdir()
    _, hd, png, sources = hd_project(folder / "HD")
    baseline = snapshot((hd, *sources, png))
    old_initial, hd_initial = folder / "old.png", folder / "hd.png"
    old_restored, hd_restored = folder / "old-restored.png", folder / "hd-restored.png"
    state = folder / "state.json"
    report = run(exe, folder / "mixed", ["--prefab-root", str(old.parent), "--open", str(old)], [
        ready(1), action(3, "preview-save", path=str(old_initial)),
        action(4, "new-tab", path=str(hd)), ready(5, 2), wait(6, 0),
        action(8, "preview-save", path=str(hd_initial)), activate(9, 1), ready(10, 1),
        action(12, "set", id=1, path="/_name", value="Legacy edited"), action(14, "save"),
        activate(16, 2), ready(17, 2), action(19, "save-session"),
    ], state=state)
    assert_events(report)
    assert_open(pages(report)[1], old)
    assert_open(pages(report)[2], hd)
    assert_color(old_initial, LEGACY_COLOR)
    assert_color(hd_initial, HD_COLOR)
    assert json.loads(old.read_text(encoding="utf-8"))[1]["_name"] == "Legacy edited"
    assert baseline == snapshot((hd, *sources, png))

    report = run(exe, folder / "restored", ["--startup-shot"], [
        ready(1, 2), wait(2, 0), action(4, "preview-save", path=str(hd_restored)),
        activate(5, 1), ready(6, 1), action(8, "preview-save", path=str(old_restored)),
        wait(9, 0), action(10, "directory-checkpoint"),
        action(11, "external-write", path=str(png.parent / "New.json.meta"),
               document={"uuid": "mixed-delta", "importer": "json"}),
        action(12, "wait-directory-refresh", dxParsedMetas=1), action(14, "directory-checkpoint"),
    ], state=state)
    assert_events(report)
    assert_open(pages(report)[1], old)
    assert_open(pages(report)[2], hd)
    assert any(load["workspace"] == 2 and load["phase"] == "document" for load in report["workspaceLoads"])
    assert_color(old_restored, LEGACY_COLOR)
    assert_color(hd_restored, HD_COLOR)
    before, after = [e for e in report["events"] if e["op"] == "directory-checkpoint"]
    revisions = lambda e: {row["id"]: row["resourceRevision"] for row in e["workspaces"]}
    assert revisions(before)[1] == revisions(after)[1] and revisions(before)[2] < revisions(after)[2]
    assert before["legacyInventoryScans"] == after["legacyInventoryScans"]
    assert baseline == snapshot((hd, *sources, png))
    print("PASS mixed project tabs, scene cache isolation, legacy save and session restore")


def index_wait_in_open_tab(exe, folder):
    container, first, _, _ = hd_project(folder / "HD")
    second = document(container / "project_hd", name="Second")
    quick = document(container / "project_hd", name="Quick")
    second_document = json.loads(second.read_text(encoding="utf-8"))
    quick_document = json.loads(quick.read_text(encoding="utf-8"))
    gate = folder / "asset-index.gate"
    gate.touch()
    # Keep both cold requests pending while checking the UI before and after its
    # progress delay. Release the worker before switching to the warm preview.
    try:
        report = run(exe, folder / "click", ["--prefab-root", str(container), "--startup-shot"], [
            ready(1), action(2, "wait-directory-refresh", contains=[str(first), str(second), str(quick)],
                             expectedCount=3, idle=True),
            *hover_click(5, "result:Shared"),
            action(8, "list-feedback-checkpoint", label="first-short"),
            action(8, "wait", ms=400),
            action(10, "list-feedback-checkpoint", label="first-long"),
            *hover_click(12, "result:Second"),
            action(15, "list-feedback-checkpoint", label="second-short"),
            action(15, "wait", ms=400),
            action(17, "list-feedback-checkpoint", label="second-long"),
            action(18, "external-remove", path=str(gate)),
            action(19, "wait-directory-refresh", document=second_document),
            action(21, "list-feedback-checkpoint", label="second-ready"),
            *hover_click(23, "result:Quick"),
            action(26, "list-feedback-checkpoint", label="quick-switch"),
            action(27, "wait-directory-refresh", document=quick_document),
            action(29, "list-feedback-checkpoint", label="quick-ready"),
        ], extra_env={"PREFAB_TEST_WORKSPACE_ASSET_WAIT_FILE": str(gate.relative_to(ROOT))})
    finally:
        gate.unlink(missing_ok=True)
    assert_events(report)
    checkpoints = {event["label"]: event for event in report["events"]
                   if event["op"] == "list-feedback-checkpoint"}
    for name in ("first-short", "first-long", "second-short", "second-long"):
        pending = checkpoints[name]
        assert not pending["current"], pending
        controls = pending["controls"]
        assert "result:Shared" in controls and "result:Second" in controls, pending
        assert ("prefab-load-progress" in controls) == name.endswith("-long"), pending
        if name.endswith("-long"):
            left, top, right, bottom = controls["prefab-load-progress"]
            assert right > left and bottom > top, pending
    first_row = checkpoints["first-long"]["selected"]
    second_row = checkpoints["second-long"]["selected"]
    assert first_row >= 0 and second_row >= 0 and first_row != second_row, checkpoints
    assert Path(checkpoints["second-ready"]["current"]) == second, checkpoints
    assert Path(checkpoints["quick-ready"]["current"]) == quick, checkpoints
    for name in ("second-ready", "quick-switch", "quick-ready"):
        assert "prefab-load-progress" not in checkpoints[name]["controls"], checkpoints[name]
    assert report["activeWorkspace"] == 1 and len(pages(report)) == 1
    page = pages(report)[1]
    assert_open(page, quick)
    assert {Path(path) for path in page["results"]} == {first, second, quick}, page
    assert page["document"] == quick_document and page["synchronousRenders"] == 0, page
    phases = {load["phase"] for load in report["workspaceLoads"]
              if load["workspace"] == 1 and load["generation"] == page["loadGeneration"]}
    assert {"document", "layout", "gpu-upload-render"}.issubset(phases), report["workspaceLoads"]
    print("PASS delayed HD progress, quick warm switch, and responsive latest selection")


def external_reload_while_loading(exe, folder):
    container, first, _, _ = hd_project(folder / "HD")
    second = document(container / "project_hd", name="Second")
    original = json.loads(first.read_text(encoding="utf-8"))
    updated = deepcopy(original)
    updated[2]["_enabled"] = False
    second_document = json.loads(second.read_text(encoding="utf-8"))
    gate = folder / "asset-index.gate"
    initial, refreshed = folder / "initial.png", folder / "refreshed.png"

    report = run(exe, folder / "reload", ["--open", str(first), "--startup-shot"], [
        ready(1), action(2, "wait-directory-refresh", document=original, resourceRefreshes=0),
        action(4, "preview-save", path=str(initial)),
        # Hold the in-flight redraw until the external edit has been applied.
        action(5, "external-write-text", path=str(gate), text="hold"),
        action(6, "workspace-load-invalidate"),
        action(8, "wait", ms=400),
        action(10, "list-feedback-checkpoint", label="redraw-pending"),
        action(11, "external-write", path=str(first), document=updated),
        action(12, "wait-directory-refresh", externalReloads=1),
        action(14, "external-remove", path=str(gate)),
        action(15, "wait-directory-refresh", document=updated),
        action(17, "list-feedback-checkpoint", label="redraw-ready"),
        action(18, "preview-save", path=str(refreshed)),
        # A later external edit to Shared must also leave the pending open of
        # Second free to complete.
        action(19, "external-write-text", path=str(gate), text="hold"),
        *hover_click(22, "result:Second"),
        action(25, "wait", ms=400),
        action(27, "list-feedback-checkpoint", label="switch-pending"),
        action(28, "external-write", path=str(first), document=original),
        action(29, "wait-directory-refresh", externalReloads=2),
        action(31, "external-remove", path=str(gate)),
        action(32, "wait-directory-refresh", document=second_document),
        action(34, "list-feedback-checkpoint", label="switch-ready"),
    ], extra_env={"PREFAB_TEST_WORKSPACE_ASSET_WAIT_FILE": str(gate.relative_to(ROOT))})

    assert_events(report)
    checkpoints = {event["label"]: event for event in report["events"]
                   if event["op"] == "list-feedback-checkpoint"}
    for label in ("redraw-pending", "switch-pending"):
        pending = checkpoints[label]
        assert Path(pending["current"]) == first and "prefab-load-progress" in pending["controls"], pending
    for label, path in (("redraw-ready", first), ("switch-ready", second)):
        completed = checkpoints[label]
        assert Path(completed["current"]) == path and "prefab-load-progress" not in completed["controls"], completed
    assert_open(pages(report)[1], second)
    assert_color(initial, HD_COLOR)
    assert_color(refreshed, HD_COLOR, present=False)
    print("PASS external reload during HD resource indexing and prefab switch")


def bitmap_font_documents(first, second, font_dir):
    font_id = "60000000-0000-4000-8000-000000000002"
    page = font_dir / "Font Page.png"
    (font_dir / "Test.fnt").write_text(
        'info face="Test" size=32\n'
        'common lineHeight=32 base=32 scaleW=64 scaleH=32 pages=1 packed=0\n'
        f'page id=0 file="{page.name}"\nchars count=1\n'
        'char id=65 x=0 y=0 width=32 height=32 xoffset=0 yoffset=0 xadvance=32 page=0 chnl=15\n',
        encoding="utf-8",
    )
    write(font_dir / "Test.fnt.meta", {"uuid": font_id, "importer": "bitmap-font"})
    Image.new("RGBA", (64, 32), HD_COLOR).save(page)
    for prefab in (first, second):
        write(prefab, [{"__type__": "cc.Prefab", "data": ref(1)}, node(prefab.stem, components=(2,)),
                       {**label(1, "A"), "_fontSize": 32, "_lineHeight": 32,
                        "_isSystemFontUsed": False, "_N$file": {"__uuid__": font_id}}])
    return page


def texture_updates_while_loading(exe, folder, renderer, bitmap_font=False):
    container, first, referenced, _ = hd_project(folder / "DX")
    second = document(container / "project_hd", name="Second")
    if bitmap_font:
        referenced = bitmap_font_documents(first, second, referenced.parents[1] / "Fonts")
    first_document = json.loads(first.read_text(encoding="utf-8"))
    second_document = json.loads(second.read_text(encoding="utf-8"))
    unrelated = referenced.with_name("Unrelated.png")
    original, replacement = folder / "original.png", folder / "replacement.png"
    Image.new("RGBA", (64, 32), HD_COLOR).save(original)
    Image.new("RGBA", (64, 32), UPDATED_COLOR).save(replacement)
    Image.new("RGBA", (64, 32), HD_COLOR).save(unrelated)
    gate = folder / "prepared.gate"
    prepared = gate.with_suffix(".gate.ready")
    before, after, active = (folder / name for name in
                             ("unrelated-preview.png", "updated-preview.png", "active-preview.png"))

    report = run(exe, folder / "session", ["--open", str(first), "--startup-shot", "--preview-renderer", renderer], [
        ready(1), wait(2, 0),
        action(4, "external-write-text", path=str(gate), text="hold"),
        *hover_click(6, "result:Second"),
        action(8, "wait-directory-refresh", fileExists=str(prepared)),
        # At this point the worker has decoded the texture and is holding the prepared frame.
        action(10, "external-copy", source=str(replacement), path=str(unrelated)),
        action(11, "wait-directory-refresh", dxTextureBatches=1),
        action(13, "external-remove", path=str(gate)),
        action(14, "wait-directory-refresh", document=second_document),
        action(16, "preview-save", path=str(before)),
        action(17, "external-remove", path=str(prepared)),
        action(18, "external-write-text", path=str(gate), text="hold"),
        *hover_click(20, "result:Shared"),
        action(22, "wait-directory-refresh", fileExists=str(prepared)),
        action(24, "external-copy", source=str(replacement), path=str(referenced)),
        action(25, "wait-directory-refresh", dxTextureBatches=2),
        # A later unrelated batch must not hide the earlier change to a texture in use.
        action(27, "external-copy", source=str(original), path=str(unrelated)),
        action(28, "wait-directory-refresh", dxTextureBatches=3),
        action(30, "external-remove", path=str(gate)),
        action(31, "wait-directory-refresh", document=first_document),
        action(33, "preview-save", path=str(after)),
        action(34, "directory-checkpoint"),
        action(35, "external-copy", source=str(original), path=str(referenced)),
        action(36, "wait-directory-refresh", dxTextureBatches=4),
        wait(37, 4),
        action(38, "directory-checkpoint"),
        action(39, "preview-save", path=str(active)),
    ], extra_env={"LOCALAPPDATA": str(folder / "user-data"),
                  "PREFAB_TEST_WORKSPACE_PIXELS_WAIT_FILE": str(gate.relative_to(ROOT))})

    assert_events(report)
    assert_open(pages(report)[1], first)
    assert_color(before, HD_COLOR)
    assert_color(after, UPDATED_COLOR)
    assert_color(active, HD_COLOR)
    before_update, after_update = (event for event in report["events"]
                                   if event["op"] == "directory-checkpoint")
    assert before_update["dxTextureBatches"] == 3 and after_update["dxTextureBatches"] == 4, report["events"]
    loads = report["workspaceLoads"]
    assert any(load["phase"] == "dx-textures-unrelated" and load["prefab"] == second.name
               for load in loads), loads
    requeues = [load for load in loads if load["phase"] == "requeue"]
    assert len(requeues) == 1, requeues
    requeue, = requeues
    assert requeue["reason"] == "dx-textures" and requeue["prefab"] == first.name, requeue
    assert Path(requeue["texture"]) == referenced, requeue
    asset = "bitmap font page" if bitmap_font else "sprite texture"
    print(f"PASS DX {renderer} ignores unrelated PNG and requeues a prepared frame when its {asset} changes")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    out = ROOT / "tests/out/gui_project_hd" / uuid.uuid4().hex[:12]
    print("Reports:", out, flush=True)
    open_and_refresh(args.exe.resolve(), out / "open")
    incremental_metadata(args.exe.resolve(), out / "delta")
    batched_refresh(args.exe.resolve(), out / "batch")
    mixed_session(args.exe.resolve(), out / "session")
    index_wait_in_open_tab(args.exe.resolve(), out / "progress")
    external_reload_while_loading(args.exe.resolve(), out / "external_reload")
    for renderer in ("gpu", "cpu"):
        texture_updates_while_loading(args.exe.resolve(), out / "texture_updates" / renderer, renderer)
    texture_updates_while_loading(args.exe.resolve(), out / "texture_updates" / "bitmap_font", "gpu",
                                  bitmap_font=True)


if __name__ == "__main__":
    main()
