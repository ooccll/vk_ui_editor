"""Actual ImGui interaction for component menus, dependencies and shared documents."""
import argparse
import json
from pathlib import Path

import gui_inspector_edit as ui


def fixture():
    return [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Root"),
            {"__type__": "cc.PrefabInfo", "root": ui.ref(1), "asset": ui.ref(0), "fileId": "root"}]


def key(frame, value):
    return [{"frame": frame, "op": "key", "key": value, "down": True},
            {"frame": frame + 1, "op": "key", "key": value, "down": False}]


def open_menu(frame=4):
    return [{"frame": frame - 2, "op": "scroll", "y": 100000}] + ui.click(frame, "component-add")


def choose(component, start=4):
    return open_menu(start) + ui.text_edit(start + 2, "component-search", component, False) + \
        ui.click(start + 12, "component-choice:" + component)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_add_component"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)

    def run(name, actions=(), data=None, frames=30, scale=1):
        return ui.run(args.exe, name, actions, data=fixture() if data is None else data, frames=frames, scale=scale)

    baseline, before, after = run("baseline")
    assert "component-add" in baseline["controls"] and not baseline["dirty"] and before == after
    category, before, after = run("category_menu", open_menu())
    assert "component-search" in category["controls"]
    category_keys = sorted((k for k in category["controls"] if k.startswith("component-category:")),
                           key=lambda k: category["controls"][k][1])
    assert category_keys == ["component-category:" + name for name in ("渲染组件", "Lua组件", "Mesh 组件", "UI 组件")]
    assert before == after and not category["dirty"]

    all_choices, before, after = run("visible_catalog", open_menu() + ui.text_edit(6, "component-search", ".", False))
    assert sum(k.startswith("component-choice:") for k in all_choices["controls"]) == 49
    assert before == after and not all_choices["dirty"]
    hidden_queries = (("碰撞组件", "Box Collider", "cc.BoxCollider"),
                      ("其他组件", "Camera", "cc.Camera"),
                      ("物理组件", "Rigid Body", "cc.RigidBody"),
                      ("物理组件/Collider", "Chain", "cc.PhysicsChainCollider"),
                      ("物理组件/Joint", "Distance", "cc.DistanceJoint"))
    for category_index, queries in enumerate(hidden_queries):
        for query_index, query in enumerate(queries):
            hidden, before, after = run(f"hidden_search_{category_index}_{query_index}", open_menu() +
                                       ui.text_edit(6, "component-search", query, False))
            assert "component-search" in hidden["controls"]
            assert not any(k.startswith("component-choice:") for k in hidden["controls"]), query
            assert before == after and not hidden["dirty"]

    by_category, before, after = run("category_add", open_menu() + ui.click(8, "component-category:UI 组件") +
                                   ui.click(12, "component-choice:cc.BlockInputEvents"))
    assert by_category["document"][3]["__type__"] == "cc.BlockInputEvents" and before == after

    outline, before, after = run("outline_dependency", choose("cc.LabelOutline"))
    assert [o["__type__"] for o in outline["document"][3:]] == ["cc.Label", "cc.LabelOutline"]
    assert outline["document"][1]["_components"] == [ui.ref(3), ui.ref(4)]
    sprite_material = [{"__uuid__": "eca5d2f2-8ef6-41c2-bbe6-f9c79d09c432"}]
    assert outline["document"][3]["_materials"] == sprite_material
    assert outline["dirty"] and before == after and outline["selected"] == 1 and "component-search" not in outline["controls"]
    assert "4:/_width" in outline["controls"] and outline["inspectorScroll"] > 0
    edited, before, after = run("outline_saved", choose("cc.LabelOutline") +
                              ui.text_edit(22, "4:/_width", "4") + ui.click(32, "save"), frames=40)
    assert not edited["dirty"] and before != after and json.loads(after)[4]["_width"] == 4

    label, before, after = run("label_created", choose("cc.Label"))
    assert label["document"][3]["_string"] == label["document"][3]["_N$string"] and before == after
    assert label["document"][3]["_materials"] == sprite_material
    assert label["propertyLabels"]["3:/_materials/0:value"] == "builtin-2d-sprite"
    label_saved, before, after = run("label_chinese_saved", choose("cc.Label") +
                                    ui.text_edit(22, "3:/_string", "火锅可以食用了", False) +
                                    ui.click(32, "save"), frames=42)
    saved_label = json.loads(after)
    assert saved_label[3]["_string"] == saved_label[3]["_N$string"] == "火锅可以食用了"
    assert saved_label[3]["_materials"] == sprite_material
    assert not label_saved["dirty"] and before != after
    label_reloaded, before, after = run("label_chinese_reloaded", data=saved_label)
    assert label_reloaded["document"][3]["_N$string"] == "火锅可以食用了" and before == after
    assert label_reloaded["document"][3]["_materials"] == sprite_material

    legacy = fixture()
    legacy[1]["_components"] = [ui.ref(3)]
    legacy.append(ui.label(1, "旧预制中文"))
    del legacy[3]["_N$string"]
    loaded_legacy, before, after = run("legacy_label_preview", data=legacy)
    assert not loaded_legacy["dirty"] and before == after and "_N$string" not in loaded_legacy["document"][3]
    saved_legacy, before, after = run("legacy_label_explicit_save", key(8, "ctrl+s"), data=legacy)
    assert not saved_legacy["dirty"] and before != after
    assert json.loads(after)[3]["_N$string"] == "旧预制中文"
    assert "_N$string" not in saved_legacy["document"][3]

    sprite, before, after = run("sprite_custom_dependency", choose("cc.Sprite"))
    assert [o["__type__"] for o in sprite["document"][3:]] == ["cc.SpriteExt", "cc.Sprite"] and before == after
    lua, _, _ = run("lua_component", choose("cc.LuaBind"))
    assert lua["document"][3]["scriptPath"] == "" and lua["document"][3]["variables"] == []
    spine, before, after = run("spine_saved", choose("sp.Skeleton") + ui.click(23, "save"))
    assert json.loads(after)[3]["__type__"] == "sp.Skeleton" and not spine["dirty"] and before != after
    dragon, _, _ = run("dragonbones", choose("dragonBones.ArmatureDisplay"))
    assert dragon["document"][3]["_N$dragonAsset"] is None

    settings = ui.PROJECT / "settings" / "project.json"
    settings.parent.mkdir(parents=True, exist_ok=True)
    settings.write_text(json.dumps({"design-resolution-width": 1280, "design-resolution-height": 720,
                                    "fit-width": True, "fit-height": False}), encoding="utf-8")
    canvas, _, saved = run("canvas_project_defaults", choose("cc.Canvas") + ui.click(23, "save"))
    components = json.loads(saved)
    assert [c["__type__"] for c in components[3:]] == ["cc.Canvas", "cc.Widget"]
    assert components[3]["_designResolution"] == {"__type__": "cc.Size", "width": 1280, "height": 720}
    assert components[3]["_fitWidth"] and not components[3]["_fitHeight"] and components[4]["_alignFlags"] == 45
    assert "3:section" in canvas["controls"] and not canvas["dirty"]

    other_project = ui.OUT / "other_canvas_project"
    other_assets = other_project / "assets"
    other_assets.mkdir(parents=True, exist_ok=True)
    (other_project / "settings").mkdir(exist_ok=True)
    (other_project / "settings/project.json").write_text('{"design-resolution-width":800,"design-resolution-height":600}',
                                                         encoding="utf-8")
    switched, _, _ = run("untitled_canvas_in_new_directory", key(3, "ctrl+n") + [
        {"frame": 8, "op": "directory", "path": str(other_assets)},
        {"frame": 11, "op": "inspect", "id": 1}] + choose("cc.Canvas", 16), frames=38)
    new_canvas = next(c for c in switched["document"] if c["__type__"] == "cc.Canvas")
    assert new_canvas["_designResolution"] == {"__type__": "cc.Size", "width": 800, "height": 600}

    _, _, saved = run("new_persistent_uuid", choose("cc.PersistentUUID") + ui.click(23, "save"))
    saved_data = json.loads(saved)
    saved_id = saved_data[3]["PersistentUUID"]
    assert len(saved_id) == 22
    reopened, _, _ = run("reopen_persistent_uuid", [], data=saved_data)
    assert reopened["document"][3]["PersistentUUID"] == saved_id and not reopened["dirty"]
    for type_name in ("cc.LayoutExt", "cc.ToggleObject"):
        extended, _, _ = run("only_" + type_name, choose(type_name))
        assert [c["__type__"] for c in extended["document"][3:]] == [type_name]

    duplicate = fixture()
    duplicate[1]["_components"] = [ui.ref(3)]
    duplicate.append({"__type__": "cc.Widget", "node": ui.ref(1), "_enabled": True, "_alignFlags": 0})
    blocked, before, after = run("duplicate_disabled", choose("cc.Widget"), duplicate)
    assert len(blocked["document"]) == 4 and not blocked["dirty"] and before == after
    assert "component-search" in blocked["controls"]
    invalid, before, after = run("invalid_draft_blocks_add", ui.text_edit(2, "1:/_opacity", "999") +
                                choose("cc.Widget", 14), frames=44)
    assert len(invalid["document"]) == 3 and invalid["error"] and before == after

    unknown, before, after = run("no_results", open_menu() + ui.text_edit(6, "component-search", "不存在的组件", False))
    assert not any(k.startswith("component-choice:") for k in unknown["controls"]) and before == after
    closed, before, after = run("escape_closes", open_menu() + key(9, "escape"))
    assert "component-search" not in closed["controls"] and before == after and not closed["dirty"]
    # Click the existing inspector navigation button outside the menu.
    outside, before, after = run("outside_closes", open_menu() + ui.click(9, "back"))
    assert "component-search" not in outside["controls"] and before == after

    working = ui.PREFABS / "Working.prefab"
    shared_actions = choose("cc.Widget") + [{"frame": 22, "op": "new-tab", "path": str(working)},
                                           {"frame": 25, "op": "inspect", "id": 1}]
    shared, before, after = run("shared_document", shared_actions, frames=34)
    assert len(shared["workspaces"]) == 2 and all(p["dirty"] for p in shared["workspaces"])
    assert shared["document"][3]["__type__"] == "cc.Widget" and "3:section" in shared["controls"] and before == after
    shared_saved, before, after = run("shared_save", shared_actions + ui.click(28, "save"), frames=36)
    assert all(not p["dirty"] for p in shared_saved["workspaces"]) and json.loads(after)[3]["__type__"] == "cc.Widget"
    external = fixture()
    external[1]["_name"] = "External"
    conflict, _, after = run("external_change_keeps_addition", choose("cc.Widget") + [
        {"frame": 22, "op": "external-write", "document": external}] + ui.click(25, "save"), frames=34)
    assert conflict["dirty"] and "外部修改" in conflict["error"] and json.loads(after) == external
    other = ui.PREFABS / "Other.prefab"
    other.write_text(json.dumps(fixture()), encoding="utf-8")
    discarded, before, after = run("discard_addition", choose("cc.Widget") +
        [{"frame": 22, "op": "open", "path": str(other)}] + ui.click(25, "confirm-discard"), frames=34)
    assert not discarded["dirty"] and len(discarded["document"]) == 3 and before == after
    changed_node, before, after = run("node_change_closes_menu", open_menu() +
        [{"frame": 10, "op": "new-tab", "path": str(other)}, {"frame": 14, "op": "inspect", "id": 1}])
    assert "component-search" not in changed_node["controls"] and before == after

    for scale in (1, 1.5, 2):
        for narrow in (False, True):
            name = f"menu_dpi_{scale}_narrow_{narrow}"
            actions = ([{"frame": 1, "op": "panel", "width": 200 * scale}] if narrow else []) + open_menu()
            menu, before, after = run(name, actions, scale=scale)
            image = ui.Image.open(ui.OUT / f"{name}.png")
            for target in ("component-search", "component-category:Lua组件"):
                x1, y1, x2, y2 = menu["controls"][target]
                assert 0 <= x1 < x2 <= image.width and 0 <= y1 < y2 <= image.height
            assert before == after
    print("All component GUI scenarios passed; screenshots and reports:", ui.OUT)


if __name__ == "__main__":
    main()
