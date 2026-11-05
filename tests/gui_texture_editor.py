"""Texture browser/import regression using isolated files and the real ASTC encoder."""
import argparse
import json
from pathlib import Path
import uuid

from PIL import Image
import gui_atlas_tools as atlas
from gui_workspace_tabs import click, right_click
from gui_ai_commands import command, tool, values as command_results
from gui_texture_meta import assert_folder_meta, assert_texture_meta, resource_files
from gui_atlas_footer import assert_stable


def action(frame, op, **values):
    return {"frame": frame, "op": op, **values}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=atlas.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--navigation-only", action="store_true")
    args = parser.parse_args()
    exe = args.exe.resolve()
    atlas.OUT = atlas.ROOT / "tests/out/gui_texture_editor" / uuid.uuid4().hex[:8]
    atlas.GAME = atlas.OUT / "中文工程"
    atlas.TOOLS = atlas.GAME / "tools/CocosCreator/project/Tools"
    atlas.PROJECT = atlas.TOOLS.parent
    atlas.MUI = atlas.GAME / "client/mui"
    atlas.SOURCE = atlas.OUT / "输入图片"
    atlas.PREFABS = atlas.PROJECT / "assets/Prefab"
    atlas.fixture()
    root = atlas.MUI / "Texture"
    folder = root / "Existing"
    folder.mkdir(parents=True)
    Image.new("RGBA", (19, 11), (150, 80, 220, 180)).save(folder / "已有.png")
    red, green, blue = atlas.SOURCE / "红色.png", atlas.SOURCE / "绿色.png", atlas.SOURCE / "子目录/蓝色.png"

    def opened(path=folder):
        return [action(2, "atlas-editor-open", directory=str(path)), action(4, "atlas-browser-wait")]

    def run(name, actions, frames=40, **kw):
        # SVN preflight is asynchronous; settle it before interacting with confirmation.
        actions = list(actions)
        for event in list(actions):
            if event.get("op") == "release" and event.get("target") == "atlas-start":
                actions.append(action(event["frame"] + 2, "atlas-wait"))
        starts = [e["frame"] for e in actions if e.get("op") == "click" and e.get("target") == "atlas-start"]
        if starts:
            actions += [action(frame, "atlas-checkpoint", label="footer")
                        for frame in range(min(starts) - 2, frames)]
        data = atlas.run(exe, name, sorted(actions, key=lambda x: x["frame"]), frames=frames, **kw)
        if starts:
            assert_stable(data)
        return data

    def imported(name, paths, destination=folder, extra=()):
        return run(name, opened(destination) + [action(10, "atlas-add-files", paths=[str(p) for p in paths]),
            *extra, action(28, "atlas-wait")])["atlas"]

    atlas_root = atlas.PROJECT / "UIAtlas2"

    def assert_root_order(snapshot):
        directories = [Path(p) for p in snapshot["atlas"]["atlasDirs"]]
        boundary = directories.index(atlas_root)
        assert directories[0] == root and boundary > 0, directories
        assert all(p.is_relative_to(root) for p in directories[:boundary]), directories
        assert all(p.is_relative_to(atlas_root) for p in directories[boundary:]), directories
        controls = snapshot["controls"]
        assert controls["atlas-dir:Texture"][1] < controls["atlas-dir:."][1], controls

    default = run("texture_first_default_atlas", [action(0, "atlas-browser-hold")]
        + click(3, "menu-atlas") + click(7, "menu-atlas-pack") + [
            action(10, "atlas-checkpoint", label="initial"),
            action(12, "atlas-browser-hold", hold=False),
            action(14, "atlas-browser-wait"),
            action(35, "atlas-checkpoint", label="scanned"),
        ])
    for snapshot in [e for e in default["events"] if e["op"] == "atlas-checkpoint"]:
        if snapshot["atlas"]["browserLoading"]:
            assert not snapshot["atlas"]["atlasImages"], snapshot["atlas"]
            continue
        assert_root_order(snapshot)
        assert snapshot["atlas"]["selectedDir"] == str(atlas_root)
        assert str(atlas_root) in snapshot["atlas"]["expandedDirectories"]
        assert str(root) not in snapshot["atlas"]["expandedDirectories"]
        assert "atlas-dir:Texture\\Existing" not in snapshot["controls"]
        assert "atlas-dir:测试" in snapshot["controls"]
    assert not default["atlas"]["browserLoading"]

    expanded = run("reopen_keeps_manual_texture_expansion",
        click(3, "menu-atlas") + click(7, "menu-atlas-pack")
        + click(12, "atlas-tree-toggle:Texture") + click(18, "atlas-close")
        + click(24, "menu-atlas") + click(28, "menu-atlas-pack"))
    assert expanded["atlas"]["selectedDir"] == str(atlas_root)
    assert str(root) in expanded["atlas"]["expandedDirectories"]
    assert "atlas-dir:Texture\\Existing" in expanded["controls"]

    reopened = run("reopen_keeps_texture_selection", opened(folder) + click(12, "atlas-close")
        + click(18, "menu-atlas") + click(22, "menu-atlas-pack") + [
            action(27, "atlas-checkpoint", label="reopened"),
            action(30, "atlas-select-dir", path=str(atlas_root)),
        ])
    snapshot = next(e for e in reopened["events"] if e["op"] == "atlas-checkpoint")
    assert_root_order(snapshot)
    assert snapshot["atlas"]["selectedDir"] == str(folder)
    assert reopened["atlas"]["selectedDir"] == str(atlas_root)

    fallback = run("missing_selection_prefers_atlas", opened(folder) + [
        action(10, "atlas-select-dir", path=str(root / "Missing")),
    ])
    assert fallback["atlas"]["selectedDir"] == str(atlas_root)
    assert_root_order(fallback)

    original_prefabs = atlas.PREFABS
    texture_only_game = atlas.OUT / "TextureOnly"
    atlas.PREFABS = texture_only_game / "tools/CocosCreator/project/assets/Prefab"
    atlas.PREFABS.mkdir(parents=True)
    texture_only_root = texture_only_game / "client/mui/Texture"
    texture_only_root.mkdir(parents=True)
    (texture_only_root / "Existing").mkdir()
    try:
        missing_atlas = run("missing_atlas_falls_back_to_texture", click(3, "menu-atlas") + click(7, "menu-atlas-pack")
            + [action(10, "atlas-checkpoint", label="initial"),
               action(15, "atlas-select-dir", path=str(texture_only_root / "Missing"))])
        snapshot = next(e for e in missing_atlas["events"] if e["op"] == "atlas-checkpoint")
        assert snapshot["atlas"]["selectedDir"] == str(texture_only_root)
        assert str(texture_only_root) in snapshot["atlas"]["expandedDirectories"]
        assert "atlas-dir:Texture\\Existing" in snapshot["controls"]
        assert missing_atlas["atlas"]["selectedDir"] == str(texture_only_root)
        assert missing_atlas["atlas"]["textureSelected"]
    finally:
        atlas.PREFABS = original_prefabs

    # More than a viewport of Texture rows before UIAtlas2 reproduces the first
    # open's stale centering target. Include nested rows to catch defaults changing
    # between visibility calculation and arrow drawing.
    scroll_dirs = [root / f"ZScroll{i:02d}" for i in range(40)]
    for directory in scroll_dirs:
        (directory / "Child").mkdir(parents=True)
    initial = run("first_open_stays_at_top", [action(0, "atlas-browser-hold")]
        + click(3, "menu-atlas") + click(7, "menu-atlas-pack") + [
            *[action(frame, "atlas-checkpoint", label=f"initial{frame}") for frame in range(9, 12)],
            action(15, "atlas-browser-hold", hold=False),
            action(17, "atlas-browser-wait"),
            action(35, "atlas-checkpoint", label="scanned"),
        ])
    for snapshot in [e for e in initial["events"] if e["op"] == "atlas-checkpoint"]:
        if snapshot["atlas"]["browserLoading"]:
            assert abs(snapshot["atlas"]["treeScrollY"]) < 1, snapshot["atlas"]
            continue
        assert_root_order(snapshot)
        state = snapshot["atlas"]
        assert abs(state["treeScrollY"]) < 1, state
        assert state["selectionReveals"] == 0, state
        assert state["selectedDir"] == str(atlas_root), state
        assert str(atlas_root) in state["expandedDirectories"], state
        assert str(root) not in state["expandedDirectories"], state
        assert str(scroll_dirs[0]) not in state["expandedDirectories"], state
        assert not any(key.startswith("atlas-dir:Texture\\") for key in snapshot["controls"])
        assert "atlas-dir:测试" in snapshot["controls"]
        tree, top = snapshot["controls"]["atlas-directory-tree"], snapshot["controls"]["atlas-dir:Texture"]
        assert tree[1] <= top[1] < top[3] <= tree[3], (tree, top)
    assert not initial["atlas"]["browserLoading"]

    target = scroll_dirs[-1] / "Child"
    located = run("explicit_open_and_reopen_locate_directory", opened(target) + [
        action(10, "atlas-checkpoint", label="explicit"),
    ] + click(12, "atlas-close") + click(18, "menu-atlas") + click(22, "menu-atlas-pack") + [
        action(35, "atlas-checkpoint", label="reopened"),
    ])
    for snapshot in [e for e in located["events"] if e["op"] == "atlas-checkpoint"]:
        state = snapshot["atlas"]
        assert state["selectedDir"] == str(target) and state["treeScrollY"] > 0, state
        assert str(target.parent) in state["expandedDirectories"], state
        tree = snapshot["controls"]["atlas-directory-tree"]
        row = snapshot["controls"]["atlas-dir:Texture\\ZScroll39\\Child"]
        assert tree[1] <= row[1] < row[3] <= tree[3], (tree, row)

    other_project = texture_only_game / "tools/CocosCreator/project"
    other_atlas = other_project / "UIAtlas2"
    (other_atlas / "Atlas").mkdir(parents=True)
    for index in range(40):
        (texture_only_root / f"Directory{index:02d}").mkdir()
    switched = run("first_open_after_project_switch", opened(target) + [
        action(10, "atlas-checkpoint", label="before"),
    ] + click(12, "atlas-close") + [
        action(18, "new-tab", root=str(other_project / "assets/Prefab")),
        action(22, "wait-workspace-ready"),
    ] + click(30, "menu-atlas") + click(34, "menu-atlas-pack") + [
        action(50, "atlas-checkpoint", label="switched"),
    ], frames=55)
    before, after = [e for e in switched["events"] if e["op"] == "atlas-checkpoint"]
    assert before["atlas"]["treeScrollY"] > 0, before["atlas"]
    assert after["atlas"]["selectedDir"] == str(other_atlas), after["atlas"]
    assert str(other_atlas) in after["atlas"]["expandedDirectories"]
    assert str(texture_only_root) not in after["atlas"]["expandedDirectories"]
    assert not any(key.startswith("atlas-dir:Texture\\") for key in after["controls"])
    assert "atlas-dir:Atlas" in after["controls"]
    assert abs(after["atlas"]["treeScrollY"]) < 1, after["atlas"]
    assert after["atlas"]["selectionReveals"] == before["atlas"]["selectionReveals"]

    for directory in scroll_dirs:
        (directory / "Child").rmdir()
        directory.rmdir()

    # Keep the no-image fallback checks above independent of the populated atlas
    # cases. Texture contains PNGs and sorts first, while the first atlas is
    # nested behind empty directories and itself has both a PNG and a child.
    default_game = atlas.OUT / "DefaultAtlas"
    default_project = default_game / "tools/CocosCreator/project"
    default_root = default_project / "UIAtlas2"
    default_texture = default_game / "client/mui/Texture"
    first_atlas = default_root / "BCategory/Nested/First"
    later_atlas = default_root / "CAtlas"
    first_image, later_image = first_atlas / "first.PNG", later_atlas / "later.png"
    for directory in (default_project / "assets/Prefab", default_root / "AEmpty",
                      default_root / "BCategory/AEmpty", first_atlas / "Child", later_atlas,
                      default_texture / "Existing"):
        directory.mkdir(parents=True)
    (default_root / "AEmpty/readme.txt").write_text("No atlas images here.", encoding="utf-8")
    for path in (first_image, first_atlas / "Child/child.png", later_image,
                 default_texture / "Existing/texture.png"):
        Image.new("RGBA", (13, 9), (180, 90, 40, 255)).save(path)

    def assert_selected_images(snapshot, directory, images, visible=True):
        state = snapshot["atlas"]
        assert state["selectedDir"] == str(directory), state
        assert set(state["atlasImages"]) == {str(path) for path in images}, state
        assert state["inputs"] == [str(directory)], state
        assert state["starts"] == 0 and not state["browserLoading"], state
        if visible:
            for path in images:
                assert "atlas-thumbnail:" + str(path) in snapshot["controls"], snapshot["controls"]

    original_prefabs = atlas.PREFABS
    atlas.PREFABS = default_project / "assets/Prefab"
    try:
        warmed = run("startup_preloads_closed_atlas_and_menu_reuses_result", [
            action(2, "atlas-browser-wait", contains=[str(first_image)], minScans=1),
            action(4, "atlas-checkpoint", label="preloaded"),
        ] + click(8, "menu-atlas") + click(12, "menu-atlas-pack") + [
            action(16, "atlas-checkpoint", label="opened"),
        ], frames=20)
        cached, opened_cache = [event for event in warmed["events"] if event["op"] == "atlas-checkpoint"]
        assert not cached["atlas"]["open"], cached["atlas"]
        assert_selected_images(cached, first_atlas, [first_image], visible=False)
        assert cached["atlas"]["inventory"]["ok"] and cached["atlas"]["inventory"]["count"] == 1, cached["atlas"]
        assert "ok" in cached["atlas"]["preview"], cached["atlas"]
        assert opened_cache["atlas"]["open"], opened_cache["atlas"]
        assert_selected_images(opened_cache, first_atlas, [first_image])
        for field in ("browserScansQueued", "browserGeneration", "directoryLoads", "inventory", "preview"):
            assert opened_cache["atlas"][field] == cached["atlas"][field], (field, cached["atlas"], opened_cache["atlas"])

        populated = run("default_atlas_selects_first_png_and_reopens_selection",
            [action(0, "atlas-browser-hold"), action(2, "atlas-checkpoint", label="preloading")]
            + click(3, "menu-atlas") + click(7, "menu-atlas-pack") + [
                action(10, "atlas-checkpoint", label="initial"),
                action(12, "atlas-browser-hold", hold=False),
                action(14, "atlas-browser-wait"),
                action(18, "atlas-checkpoint", label="default"),
                action(20, "atlas-select-dir", path=str(later_atlas)),
                action(22, "atlas-browser-wait"),
            ] + click(28, "atlas-close") + click(36, "menu-atlas") + click(40, "menu-atlas-pack") + [
                action(44, "atlas-browser-wait"),
                action(48, "atlas-checkpoint", label="reopened"),
            ], frames=52)
        pending, initial, selected, reopened = [event for event in populated["events"] if event["op"] == "atlas-checkpoint"]
        assert not pending["atlas"]["open"] and pending["atlas"]["browserLoading"], pending["atlas"]
        assert pending["atlas"]["browserScansQueued"] > 0, pending["atlas"]
        for field in ("browserScansQueued", "browserGeneration"):
            assert initial["atlas"][field] == pending["atlas"][field], (field, pending["atlas"], initial["atlas"])
        assert initial["atlas"]["browserLoading"], initial["atlas"]
        assert_selected_images(selected, first_atlas, [first_image])
        directories = [Path(path) for path in selected["atlas"]["atlasDirs"]]
        boundary = directories.index(default_root)
        assert directories[0] == default_texture and boundary > 0, directories
        assert all(path.is_relative_to(default_texture) for path in directories[:boundary]), directories
        assert all(path.is_relative_to(default_root) for path in directories[boundary:]), directories
        assert set(selected["atlas"]["expandedDirectories"]) == {
            str(default_root), str(first_atlas.parent), str(first_atlas.parent.parent)}, selected["atlas"]
        assert abs(selected["atlas"]["treeScrollY"]) < 1, selected["atlas"]
        assert selected["atlas"]["selectionReveals"] == 0, selected["atlas"]
        assert_selected_images(reopened, later_atlas, [later_image])

        explicit_root = run("explicit_atlas_root_is_not_replaced_by_default", opened(default_root))
        assert explicit_root["atlas"]["selectedDir"] == str(default_root), explicit_root["atlas"]
        assert not explicit_root["atlas"]["atlasImages"], explicit_root["atlas"]

        manual = run("manual_selection_during_default_scan_wins",
            [action(0, "atlas-browser-hold")] + click(3, "menu-atlas") + click(7, "menu-atlas-pack") + [
                action(10, "atlas-checkpoint", label="pending-default"),
                action(11, "atlas-select-dir", path=str(later_atlas)),
                action(14, "atlas-browser-hold", hold=False),
                action(16, "atlas-browser-wait"),
                action(20, "atlas-checkpoint", label="manual"),
                action(32, "atlas-checkpoint", label="settled"),
            ])
        snapshots = [event for event in manual["events"] if event["op"] == "atlas-checkpoint"]
        assert snapshots[0]["atlas"]["browserLoading"], snapshots[0]["atlas"]
        for snapshot in snapshots[1:]:
            assert_selected_images(snapshot, later_atlas, [later_image])

        added_image = first_atlas / "external-added.png"
        external = run("closed_atlas_preload_tracks_external_png_add_and_remove", [
            action(2, "atlas-browser-wait", contains=[str(first_image)], minScans=1),
        ] + click(5, "menu-atlas") + click(9, "menu-atlas-pack") + [
            action(12, "atlas-checkpoint", label="original"),
        ] + click(15, "atlas-close") + [
            action(18, "external-copy", source=str(later_image), path=str(added_image)),
            action(20, "atlas-browser-wait", contains=[str(first_image), str(added_image)]),
            action(24, "atlas-checkpoint", label="added-closed"),
        ] + click(27, "menu-atlas") + click(31, "menu-atlas-pack") + [
            action(34, "atlas-checkpoint", label="added-opened"),
        ] + click(37, "atlas-close") + [
            action(40, "external-remove", path=str(added_image)),
            action(42, "atlas-browser-wait", contains=[str(first_image)], excludes=[str(added_image)]),
            action(46, "atlas-checkpoint", label="removed-closed"),
        ] + click(49, "menu-atlas") + click(53, "menu-atlas-pack") + [
            action(56, "atlas-checkpoint", label="removed-opened"),
        ], frames=60)
        original, added_closed, added_opened, removed_closed, removed_opened = [
            event for event in external["events"] if event["op"] == "atlas-checkpoint"]
        for closed, opened_again, images in ((added_closed, added_opened, [first_image, added_image]),
                                            (removed_closed, removed_opened, [first_image])):
            assert not closed["atlas"]["open"] and opened_again["atlas"]["open"], (closed["atlas"], opened_again["atlas"])
            assert_selected_images(closed, first_atlas, images, visible=False)
            assert_selected_images(opened_again, first_atlas, images)
            assert opened_again["atlas"]["browserScansQueued"] == closed["atlas"]["browserScansQueued"], (
                closed["atlas"], opened_again["atlas"])
            assert closed["atlas"]["inventory"]["count"] == len(images), closed["atlas"]
        assert original["atlas"]["browserScansQueued"] < added_closed["atlas"]["browserScansQueued"], external["atlas"]
        assert added_closed["atlas"]["browserScansQueued"] < removed_closed["atlas"]["browserScansQueued"], external["atlas"]
        assert not added_image.exists()

        switched_game = atlas.OUT / "DefaultAtlasSwitched"
        switched_project = switched_game / "tools/CocosCreator/project"
        switched_root = switched_project / "UIAtlas2"
        switched_atlas = switched_root / "Category/First"
        switched_image = switched_atlas / "switched.png"
        for directory in (switched_project / "assets/Prefab", switched_root / "AEmpty", switched_atlas):
            directory.mkdir(parents=True)
        Image.new("RGBA", (11, 7), (50, 160, 210, 255)).save(switched_image)
        switched = run("project_switch_selects_its_first_png_atlas",
            click(3, "menu-atlas") + click(7, "menu-atlas-pack") + [
                action(10, "atlas-browser-wait"),
                action(12, "atlas-checkpoint", label="original"),
            ] + click(15, "atlas-close") + [
                action(20, "new-tab", root=str(switched_project / "assets/Prefab")),
                action(24, "wait-workspace-ready"),
            ] + click(30, "menu-atlas") + click(34, "menu-atlas-pack") + [
                action(38, "atlas-browser-wait"),
                action(42, "atlas-checkpoint", label="switched"),
            ], frames=46)
        before, after = [event for event in switched["events"] if event["op"] == "atlas-checkpoint"]
        assert_selected_images(before, first_atlas, [first_image])
        assert_selected_images(after, switched_atlas, [switched_image])
        assert set(after["atlas"]["expandedDirectories"]) == {
            str(switched_root), str(switched_atlas.parent)}, after["atlas"]
        assert abs(after["atlas"]["treeScrollY"]) < 1, after["atlas"]
        assert after["atlas"]["selectionReveals"] == before["atlas"]["selectionReveals"], after["atlas"]

        # Two projects can resolve to the same atlas source tree. Its existing
        # watcher is retained and must not be awaited as a newly attached root.
        shared_project = atlas.OUT / "SharedAtlasProject/tools/CocosCreator/project"
        (shared_project / "assets/Prefab").mkdir(parents=True)
        atlas.junction(shared_project / "UIAtlas2", default_root)
        shared = run("project_switch_reuses_shared_atlas_watcher", [
            action(2, "atlas-browser-wait", contains=[str(first_image)]),
            action(6, "new-tab", root=str(shared_project / "assets/Prefab")),
            action(10, "wait-workspace-ready"),
            action(14, "atlas-browser-wait", contains=[str(first_image)]),
            action(18, "atlas-checkpoint", label="shared-preloaded"),
        ] + click(22, "menu-atlas") + click(26, "menu-atlas-pack") + [
            action(30, "atlas-checkpoint", label="shared-opened"),
        ], frames=34)
        shared_cached, shared_opened = [event for event in shared["events"] if event["op"] == "atlas-checkpoint"]
        assert not shared_cached["atlas"]["open"] and shared_opened["atlas"]["open"]
        assert_selected_images(shared_cached, first_atlas, [first_image], visible=False)
        assert_selected_images(shared_opened, first_atlas, [first_image])
        assert shared_cached["atlas"]["browserScansQueued"] == shared_opened["atlas"]["browserScansQueued"]
    finally:
        atlas.PREFABS = original_prefabs

    if args.navigation_only:
        print("All Texture ordering and navigation checks passed.", atlas.OUT, flush=True)
        return

    first = run("browse_without_conversion", opened())
    assert first["atlas"]["textureSelected"] and first["atlas"]["starts"] == 0
    assert {str(root), str(atlas.PROJECT / "UIAtlas2")} <= set(first["atlas"]["atlasDirs"])
    assert "atlas-start" in first["controls"] and first["atlas"]["canStart"]
    assert not (folder / "已有.ktx").exists()
    selected = run("preview_existing_png", opened() + [action(10, "atlas-select-image", path=str(folder / "已有.png"))])
    assert selected["atlas"]["previewWidth"] == 19 and selected["atlas"]["previewHeight"] == 11

    created = run("create_texture_directory", opened(root) + [action(8, "atlas-new-directory", name="New123")])
    target = root / "New123"
    assert target.is_dir() and created["atlas"]["selectedDir"] == str(target)
    assert created["atlas"]["lastEdit"] == "已新建目录"
    assert_folder_meta(target)
    invalid = run("invalid_directory_name", opened(root) + [action(8, "atlas-new-directory", name="../Invalid")])
    assert "名称" in invalid["atlas"]["error"] and not (atlas.MUI / "Invalid").exists()
    duplicate = run("duplicate_directory", opened(root) + [action(8, "atlas-new-directory", name="New123")])
    assert "已存在" in duplicate["atlas"]["error"]
    modal = run("create_directory_context_menu", opened(root) + right_click(10, "atlas-dir:Texture")
                + click(15, "atlas-new-directory") + click(20, "atlas-new-directory-name")
                + [action(23, "text", value="UITest01")] + click(27, "atlas-new-directory-confirm"))
    assert (root / "UITest01").is_dir() and modal["atlas"]["selectedDir"] == str(root / "UITest01")
    assert_folder_meta(root / "UITest01")

    added = imported("multi_add_without_conversion", [red, green], target)
    assert added["starts"] == 0 and added["canStart"] and not added["pendingConfirmation"]
    assert set(added["atlasImages"]) == {str(target / red.name), str(target / green.name)}
    assert not list(target.glob("*.ktx")) and not list(target.glob("*.meta"))
    converted = run("manual_multi_conversion", opened(target) + click(12, "atlas-start")
                    + [action(28, "atlas-wait")])["atlas"]
    assert converted["result"]["ok"] and converted["result"]["completed"] == 2 and converted["starts"] == 1
    for source, size in [(red, (13, 9)), (green, (16, 16))]:
        assert (target / source.name).read_bytes() == source.read_bytes()
        atlas.ktx(target / (source.stem + ".ktx"), *size)
        assert_texture_meta(target / source.name, *size)
    assert not (atlas.PROJECT / "Texture").exists()
    assert not list(target.glob("*.plist")) and len(list(target.glob("*.meta"))) == 4
    unchanged = {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in target.iterdir() if p.is_file()}
    skipped = run("fallback_skips_success_across_restart", opened(target) + click(12, "atlas-start"))["atlas"]
    assert skipped["starts"] == 0 and skipped["result"]["completed"] == 0
    assert skipped["textureSelection"]["mode"] == "records" and skipped["textureSelection"]["skipped"] == 2
    assert unchanged == {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in unchanged}
    Image.new("RGB", (16, 16), (50, 80, 90)).save(target / "绿色.png")
    rollback_before = atlas.digest(resource_files(target / "绿色.png"))
    with atlas.deny_replace(target / "绿色.ktx.meta"):
        failed = run("meta_publish_failure_rolls_back_ktx", opened(target) + click(12, "atlas-start")
                     + click(20, "texture-overwrite") + [action(28, "atlas-wait")])["atlas"]["result"]
        assert failed["failed"] == 1 and not failed["ok"]
    assert atlas.digest([Path(p) for p in rollback_before]) == rollback_before
    (target / green.name).write_bytes(green.read_bytes())
    rollback_before = atlas.digest(resource_files(target / "绿色.png"))

    missing_tools = atlas.OUT / "MissingEncoder"
    missing_tools.mkdir()
    without_encoder = root / "WithoutEncoder"
    without_encoder.mkdir()
    added = run("adding_does_not_require_encoder", opened(without_encoder)
                + [action(10, "atlas-add-files", paths=[str(red)])],
                env={"PREFAB_PREVIEW_ATLAS_TOOLS": str(missing_tools)})["atlas"]
    assert added["starts"] == 0 and not added["error"] and (without_encoder / red.name).is_file()
    failed = run("missing_encoder_preserves_files", opened(without_encoder) + click(12, "atlas-start"),
                 env={"PREFAB_PREVIEW_ATLAS_TOOLS": str(missing_tools)})["atlas"]
    assert failed["starts"] == 0 and "缺少工具文件" in failed["error"]
    assert (without_encoder / red.name).read_bytes() == red.read_bytes() and not list(without_encoder.glob("*.ktx"))
    assert atlas.digest([Path(p) for p in rollback_before]) == rollback_before

    directory = root / "Directory"
    directory.mkdir()
    by_dir = run("directory_drop_only_copies", opened(directory) + [
        action(10, "drop-files", target="atlas-editor-thumbnails", paths=[str(atlas.SOURCE / "子目录")]),
        action(28, "atlas-wait")])
    assert by_dir["atlas"]["starts"] == 0 and (directory / blue.name).read_bytes() == blue.read_bytes()
    assert not (directory / "蓝色.ktx").exists()
    by_dir = run("directory_manual_conversion", opened(directory) + click(12, "atlas-start") + [action(28, "atlas-wait")])
    assert by_dir["atlas"]["result"]["ok"]
    atlas.ktx(directory / "蓝色.ktx", 7, 11)
    dropped = root / "Dropped"
    dropped.mkdir()
    drop = run("drop_only_copies", opened(dropped) + [action(10, "drop-files", target="atlas-editor-thumbnails", paths=[str(red)]), action(28, "atlas-wait")])
    assert drop["atlas"]["starts"] == 0 and (dropped / red.name).read_bytes() == red.read_bytes()
    assert not (dropped / "红色.ktx").exists()
    drop = run("drop_manual_conversion", opened(dropped) + click(12, "atlas-start") + [action(28, "atlas-wait")])
    assert drop["atlas"]["result"]["ok"]
    atlas.ktx(dropped / "红色.ktx", 13, 9)

    Image.new("RGBA", (13, 9), (25, 75, 200, 160)).save(red)
    before = atlas.digest([target / "红色.png", target / "红色.ktx"])
    pending = run("whole_batch_overwrite_preview", opened(target) + [action(10, "atlas-add-files", paths=[str(red), str(blue)])])
    assert "texture-copy-overwrite" in pending["controls"] and pending["atlas"]["starts"] == 0
    assert not (target / "蓝色.ktx").exists() and atlas.digest([target / "红色.png", target / "红色.ktx"]) == before
    cancelled = run("cancel_copy_overwrite", opened(target) + [action(10, "atlas-add-files", paths=[str(red), str(blue)])] + click(20, "texture-copy-cancel"))
    assert cancelled["atlas"]["starts"] == 0 and not (target / "蓝色.png").exists()
    accepted = run("confirm_whole_copy_batch", opened(target) + [action(10, "atlas-add-files", paths=[str(red), str(blue)])] + click(20, "texture-copy-overwrite"))
    assert accepted["atlas"]["starts"] == 0 and (target / blue.name).read_bytes() == blue.read_bytes()
    assert not (target / "蓝色.ktx").exists()
    pending = run("conversion_overwrite_preview", opened(target) + click(12, "atlas-start"))
    assert "texture-overwrite" in pending["controls"] and pending["atlas"]["starts"] == 0
    assert pending["atlas"]["textureOverwriteExisting"]
    assert all(not p.lower().endswith(".png") for p in pending["atlas"]["textureOverwriteExisting"])
    cancelled = run("cancel_conversion_keeps_added_png", opened(target) + click(12, "atlas-start") + click(20, "texture-overwrite-cancel"))
    assert cancelled["atlas"]["starts"] == 0 and (target / blue.name).is_file() and not (target / "蓝色.ktx").exists()
    accepted = run("confirm_changed_images_conversion", opened(target) + click(12, "atlas-start")
                   + click(20, "texture-overwrite") + [action(28, "atlas-wait")])
    assert accepted["atlas"]["result"]["completed"] == 2
    assert accepted["atlas"]["textureSelection"]["skipped"] == 1
    atlas.ktx(target / "蓝色.ktx", 7, 11)

    other = atlas.SOURCE / "重复"
    other.mkdir()
    Image.new("RGBA", (5, 5), "white").save(other / red.name)
    conflict = imported("flatten_name_conflict", [red, other / red.name], folder)
    assert conflict["starts"] == 0 and "冲突" in conflict["error"]
    assert not (folder / red.name).exists()

    same = run("add_source_already_in_destination", opened(target)
               + [action(10, "atlas-add-files", paths=[str(target / red.name)])])
    assert same["atlas"]["starts"] == 0 and not same["atlas"]["pendingConfirmation"] and not same["atlas"]["error"]

    # Existing files and external copies must work without any atlas-add-files action.
    manual = root / "Manual"
    (manual / "Child").mkdir(parents=True)
    (manual / red.name).write_bytes(red.read_bytes())
    (manual / "Child" / blue.name).write_bytes(blue.read_bytes())
    preexisting = run("convert_manual_copy_before_open", opened(manual) + click(12, "atlas-start") + [action(28, "atlas-wait")])
    assert preexisting["atlas"]["result"]["completed"] == 1
    atlas.ktx(manual / "红色.ktx", 13, 9)
    assert not (manual / "Child/蓝色.ktx").exists()
    # Replacing the PNG must regenerate an already existing KTX.
    old_ktx = (manual / "红色.ktx").read_bytes()
    replaced = run("reconvert_existing_ktx_after_external_replace", opened(manual) + [
        action(10, "external-copy", source=str(green), path=str(manual / red.name)),
    ] + click(12, "atlas-start") + click(20, "texture-overwrite") + [action(28, "atlas-wait")])
    assert replaced["atlas"]["result"]["completed"] == 1 and (manual / "红色.ktx").read_bytes() != old_ktx
    atlas.ktx(manual / "红色.ktx", 16, 16)

    empty = root / "Empty"
    empty.mkdir()
    no_images = run("empty_directory_start", opened(empty) + click(12, "atlas-start"))
    assert no_images["atlas"]["starts"] == 0 and "当前目录没有需要转换的图片" in no_images["atlas"]["textureNotice"]
    external = run("external_copy_after_empty_snapshot", opened(empty) + [
        action(10, "atlas-checkpoint", label="empty"),
        action(12, "external-copy", source=str(green), path=str(empty / green.name)),
    ] + click(18, "atlas-start") + [action(28, "atlas-wait")])
    snapshot = next(e for e in external["events"] if e["op"] == "atlas-checkpoint")
    assert snapshot["atlas"]["inventory"]["count"] == 0 and snapshot["atlas"]["canStart"]
    assert external["atlas"]["result"]["completed"] == 1
    atlas.ktx(empty / "绿色.ktx", 16, 16)
    switched_start = run("convert_current_directory_after_switch", opened(manual) + [
        action(10, "atlas-select-dir", path=str(directory)), action(12, "atlas-browser-wait"),
    ] + click(16, "atlas-start") + [action(28, "atlas-wait")])
    assert switched_start["atlas"]["result"]["completed"] == 0
    assert switched_start["atlas"]["textureSelection"]["skipped"] == 1

    bad = atlas.SOURCE / "坏图.png"
    bad.write_bytes(b"invalid PNG")
    partial = root / "Partial"
    partial.mkdir()
    (partial / bad.name).write_bytes(b"old PNG")
    (partial / "坏图.ktx").write_bytes(b"old KTX")
    run("copy_bad_image_without_conversion", opened(partial) + [action(10, "atlas-add-files", paths=[str(red), str(bad)])] + click(20, "texture-copy-overwrite"))
    result = run("bad_image_keeps_added_png_and_old_ktx", opened(partial) + click(12, "atlas-start") + click(20, "texture-overwrite") + [action(28, "atlas-wait")])["atlas"]["result"]
    assert result["completed"] == 1 and result["failed"] == 1
    assert (partial / bad.name).read_bytes() == bad.read_bytes() and (partial / "坏图.ktx").read_bytes() == b"old KTX"

    big = atlas.SOURCE / "大图.png"
    Image.new("RGBA", (1024, 1024), (30, 40, 70, 123)).save(big)
    stopping = root / "Cancel"
    stopping.mkdir()
    (stopping / big.name).write_bytes(b"previous PNG")
    (stopping / "大图.ktx").write_bytes(b"previous KTX")
    run("add_before_cancellation", opened(stopping) + [action(10, "atlas-add-files", paths=[str(big)])] + click(20, "texture-copy-overwrite"))
    result = run("cancel_running_conversion", opened(stopping) + click(12, "atlas-start") + click(20, "texture-overwrite") + [action(23, "atlas-cancel"), action(28, "atlas-wait")])["atlas"]["result"]
    assert result["cancelled"] and result["completed"] == 0
    assert (stopping / big.name).read_bytes() == big.read_bytes() and (stopping / "大图.ktx").read_bytes() == b"previous KTX"

    raced = run("source_change_during_encoding_keeps_old_products", opened(stopping) + click(12, "atlas-start")
                + click(20, "texture-overwrite") + [
                    action(24, "external-copy", source=str(green), path=str(stopping / big.name)),
                    action(28, "atlas-wait"),
                ])["atlas"]["result"]
    assert raced["completed"] == 0 and raced["failed"] == 1 and "源 PNG" in raced["errors"][0], raced
    assert (stopping / big.name).read_bytes() == green.read_bytes()
    assert (stopping / "大图.ktx").read_bytes() == b"previous KTX" and not list(stopping.glob("*.meta"))
    retry = run("source_change_retry_succeeds", opened(stopping) + click(12, "atlas-start")
                + click(20, "texture-overwrite") + [action(28, "atlas-wait")])["atlas"]["result"]
    assert retry["ok"] and retry["completed"] == 1

    before_rename = json.loads((target / "红色.png.meta").read_text(encoding="utf-8"))
    run("rename_texture_frame_key", opened(target) + [
        action(10, "atlas-rename", path=str(target / "红色.png"), name="Renamed.png", confirm=True)])
    after_rename = json.loads((target / "Renamed.png.meta").read_text(encoding="utf-8"))
    assert set(after_rename["subMetas"]) == {"Renamed"}
    assert after_rename["uuid"] == before_rename["uuid"]
    assert after_rename["subMetas"]["Renamed"]["uuid"] == next(iter(before_rename["subMetas"].values()))["uuid"]
    run("rename_texture_frame_back", opened(target) + [
        action(10, "atlas-rename", path=str(target / "Renamed.png"), name="红色.png", confirm=True)])
    for suffix in [".png.meta", ".ktx.meta"]:
        (target / ("红色" + suffix)).write_text(json.dumps({"uuid": "keep-uuid"}), encoding="utf-8")
    renamed = run("rename_pair_and_meta", opened(target) + [action(10, "atlas-rename", path=str(target / "红色.png"), name="改名.png", confirm=True)])
    assert not renamed["atlas"]["error"]
    for suffix in [".png", ".ktx", ".png.meta", ".ktx.meta"]:
        assert (target / ("改名" + suffix)).is_file() and not (target / ("红色" + suffix)).exists()
    assert json.loads((target / "改名.png.meta").read_text()) == {"uuid": "keep-uuid"}
    (target / "占用.ktx").write_bytes(b"orphan")
    rejected = run("rename_sidecar_collision", opened(target) + [action(10, "atlas-rename", path=str(target / "改名.png"), name="占用.png", confirm=True)])
    assert "已存在" in rejected["atlas"]["error"] and (target / "改名.png").exists()
    run("delete_pair_and_meta", opened(target) + [action(10, "atlas-delete", path=str(target / "改名.png"))] + click(20, "atlas-delete-confirm"))
    for suffix in [".png", ".ktx", ".png.meta", ".ktx.meta"]:
        assert not (target / ("改名" + suffix)).exists()

    for name, op, path, values in [
        ("protect_texture_root", "atlas-delete", root, {}),
        ("protect_atlas_root", "atlas-rename", atlas.PROJECT / "UIAtlas2", {"name": "Moved"}),
        ("reject_outside_delete", "atlas-delete", red, {}),
        ("reject_outside_create", "atlas-new-directory", atlas.MUI, {"name": "Outside"}),
    ]:
        result = run(name, opened(root) + [action(10, op, path=str(path), confirm=True, **values)])
        assert result["atlas"]["error"] and root.is_dir() and red.is_file()
    escaped = atlas.OUT / "Escaped"
    escaped.mkdir()
    atlas.junction(root / "Escape", escaped)
    denied = run("reject_texture_junction_escape", opened(root) + [
        action(10, "atlas-new-directory", path=str(root / "Escape"), name="Denied"),
    ])
    assert denied["atlas"]["error"] and not (escaped / "Denied").exists()

    cmd = run("command_import_reports_running", opened(folder) + [
        action(10, "atlas-command", command="atlas.import", parameters={"path": str(folder), "inputs": [str(green)]}),
        action(11, "atlas-checkpoint", label="started"), action(28, "atlas-wait"),
    ])
    started = next(e for e in cmd["events"] if e["op"] == "atlas-checkpoint")
    assert started["atlas"]["result"].get("status") == "running" or cmd["atlas"]["result"].get("completed") == 1
    assert cmd["atlas"]["result"]["ok"]
    ai_source = atlas.PROJECT / "assets/Texture/command.png"
    ai_source.parent.mkdir(parents=True)
    ai_source.write_bytes(green.read_bytes())
    ai_target = root / "AIImport"
    host = run("host_import_background_job", [action(3, "ai-prompt", text="创建目录并导入 Texture 图片"),
        action(4, "ai-test-begin"), command(7, "atlas.create", {"path": str(root), "name": "AIImport"}),
        command(11, "atlas.import", {"path": str(ai_target), "inputs": [str(ai_source)]}, record="texture"),
        tool(18, "wait_job", args={"timeoutMs": 10000}, jobFrom="texture", waitForJob=True),
        action(24, "ai-test-end")])
    results = command_results(host)
    assert all(r.get("ok") for r in results), results
    assert results[1]["status"] == "running" and results[1]["jobId"]
    assert results[2]["status"] == "succeeded" and results[2]["result"]["completed"] == 1
    atlas.ktx(ai_target / "command.ktx", 16, 16)
    back = run("switch_back_to_atlas", opened(folder) + [action(10, "atlas-select-dir", path=str(atlas.PROJECT / "UIAtlas2/测试"))])
    assert not back["atlas"]["textureSelected"] and "atlas-start" in back["controls"]
    (target / "Nested").mkdir()
    searched = run("texture_search_and_navigation", opened(root) + [action(10, "atlas-tree-search", query="New123")])
    assert "atlas-dir:Texture\\New123\\Nested" in searched["controls"]
    switched = run("texture_tree_click", opened(root) + click(12, "atlas-dir:Texture\\New123"))
    assert switched["atlas"]["selectedDir"] == str(target) and switched["atlas"]["canStart"]

    # Folder META follows a directory rename and is recycled with the directory.
    meta_dir = root / "MetaDir"
    run("create_directory_with_meta", opened(root) + [action(8, "atlas-new-directory", name="MetaDir")])
    original_folder_uuid = assert_folder_meta(meta_dir)["uuid"]
    renamed_dir = run("rename_directory_with_meta", opened(root) + [
        action(10, "atlas-rename", path=str(meta_dir), name="MetaRenamed", confirm=True)])
    assert not renamed_dir["atlas"]["error"] and (root / "MetaRenamed").is_dir()
    assert not meta_dir.exists() and not Path(str(meta_dir) + ".meta").exists()
    assert assert_folder_meta(root / "MetaRenamed")["uuid"] == original_folder_uuid
    recreated = run("recreate_directory_after_rename", opened(root) + [
        action(8, "atlas-new-directory", name="MetaDir")])
    assert not recreated["atlas"]["error"], recreated["atlas"]
    assert assert_folder_meta(meta_dir)["uuid"] != original_folder_uuid
    assert assert_folder_meta(root / "MetaRenamed")["uuid"] == original_folder_uuid
    run("delete_directory_with_meta", opened(root) + [
        action(10, "atlas-delete", path=str(root / "MetaRenamed"), confirm=True)])
    assert not (root / "MetaRenamed").exists() and not (root / "MetaRenamed.meta").exists()
    print("All Texture editor checks passed.", atlas.OUT, flush=True)


if __name__ == "__main__":
    main()
