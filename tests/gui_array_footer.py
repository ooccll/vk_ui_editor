"""Check generic Inspector array footers using real ImGui clicks and control bounds."""
import argparse
import json
from pathlib import Path

import gui_inspector_edit as ui
from gui_list_view import hover_click as click


def assert_footer(report, path, count, last_control):
    controls = report["controls"]
    add, number = controls[path + ":add"], controls[path + ":count"]
    assert controls[last_control][3] <= min(add[1], number[1]), path
    assert add[2] <= number[0] and max(add[1], number[1]) < min(add[3], number[3]), path
    for i in range(count):
        assert add[0] == controls[f"{path}/{i}:remove"][0], (path, i)
    assert report["propertyLabels"][path + ":count"] == str(count)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_array_footer"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)

    def run(name, component, actions=(), scale=1):
        data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Arrays", components=(2,)),
                {**component, "node": ui.ref(1), "_enabled": True}]
        actions = click(3, "1:section") + list(actions)
        report, before, after = ui.run(args.exe, name, actions=actions, data=data,
                                       frames=actions[-1]["frame"] + 6, scale=scale)
        assert before == after
        return report

    events = "2:/clickEvents"
    button = {"__type__": "cc.Button", "clickEvents": None}
    closed = run("button_collapsed", button)
    assert events + ":expand" in closed["controls"]
    assert all(events + suffix not in closed["controls"] for suffix in (":add", ":count"))
    expand = click(9, events + ":expand")
    empty = run("button_null_array", button, expand)
    assert_footer(empty, events, 0, events + ":label")
    assert empty["document"][2]["clickEvents"] is None and not empty["dirty"]

    add_event = expand + click(15, events + ":add") + click(21, events + "/0:expand")
    edited = run("button_edit_event", button, add_event + ui.text_edit(27, events + "/0/handler", "onTap"))
    assert edited["document"][2]["clickEvents"][0]["handler"] == "onTap"
    assert_footer(edited, events, 1, events + "/0/customEventData")
    assert empty["controls"][events + ":add"][0] == edited["controls"][events + "/0:remove"][0]
    removed = run("button_remove_event", button, add_event + click(27, events + "/0:remove"))
    assert removed["document"][2]["clickEvents"] == []
    assert_footer(removed, events, 0, events + ":label")

    material_uuid = "c1000000-0000-4000-8000-000000000001"
    material = ui.PROJECT / "assets/Example.mtl"
    material.write_text('{"__type__":"cc.Material"}', encoding="utf-8")
    material.with_suffix(".mtl.meta").write_text(json.dumps({"uuid": material_uuid, "importer": "material"}),
                                                 encoding="utf-8")
    materials = "2:/_materials"
    sprite = {"__type__": "cc.Sprite", "_materials": [None]}
    expand = click(9, materials + ":expand")
    assign = (expand + click(15, materials + ":add") + click(21, materials + "/1") +
              click(60, "asset-choice:" + material_uuid) + click(66, "reference-confirm"))
    assigned = run("sprite_assign_material", sprite, assign)
    assert assigned["document"][2]["_materials"] == [None, {"__uuid__": material_uuid}]
    assert_footer(assigned, materials, 2, materials + "/1")

    custom = {"__type__": "cc.Button", "customValues": [[3, 4]]}
    outer = "2:/customValues"
    inner = outer + "/0"
    show_nested = click(9, outer + ":expand") + click(15, inner + ":expand")
    for scale in (1, 1.25, 1.5, 2):
        nested = run(f"nested_{scale}", custom, show_nested, scale)
        assert_footer(nested, inner, 2, inner + "/1")
        assert_footer(nested, outer, 1, inner + ":count")
        assert nested["controls"][outer + ":add"][0] < nested["controls"][inner + ":add"][0]
        assert not nested["dirty"]
    print("PASS Button events, Sprite materials and nested array footers")


if __name__ == "__main__":
    main()
