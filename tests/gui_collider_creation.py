"""Compare the editor's sprite-based chain collider with a local Creator 2.4.9 sample."""
import argparse
import json
from pathlib import Path

import gui_inspector_edit as ui
from gui_add_component import fixture


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    ui.OUT = ui.ROOT / "tests/out/gui_collider_creation"
    ui.PROJECT = ui.OUT / "project"
    ui.PREFABS = ui.PROJECT / "assets/Prefab"
    ui.PREFABS.mkdir(parents=True, exist_ok=True)
    texture_id = "cb000000-0000-4000-8000-000000000001"
    frame_id = "cb000000-0000-4000-8000-000000000002"
    asset = ui.PROJECT / "assets/Shape.png"
    image = ui.Image.new("RGBA", (5, 5))
    for y, row in enumerate(("11111", "11000", "11000", "11000", "11110")):
        for x, filled in enumerate(row):
            if filled == "1":
                image.putpixel((x, y), (255, 255, 255, 255))
    image.save(asset)
    frame = {"importer": "sprite-frame", "uuid": frame_id, "rawTextureUuid": texture_id, "width": 5, "height": 5}
    rotated_id = "cb000000-0000-4000-8000-000000000003"
    rgb_id = "cb000000-0000-4000-8000-000000000004"
    rgb_texture_id = "cb000000-0000-4000-8000-000000000005"
    rotated = {**frame, "uuid": rotated_id, "rotated": True}
    asset.with_suffix(".png.meta").write_text(json.dumps({"importer": "texture", "uuid": texture_id,
                                                          "subMetas": {"Shape": frame, "Rotated": rotated}}), encoding="utf-8")
    rgb = ui.PROJECT / "assets/RGB.png"
    ui.Image.new("RGB", (5, 5), (100, 110, 120)).save(rgb)
    rgb.with_suffix(".png.meta").write_text(json.dumps({"importer": "texture", "uuid": rgb_texture_id,
        "subMetas": {"RGB": {**frame, "uuid": rgb_id, "rawTextureUuid": rgb_texture_id}}}), encoding="utf-8")
    data = fixture()
    data[1].update(_contentSize={"__type__": "cc.Size", "width": 50, "height": 50},
                   _anchorPoint={"__type__": "cc.Vec2", "x": 0.25, "y": 0.75}, _components=[ui.ref(3)])
    data.append({"__type__": "cc.Sprite", "node": ui.ref(1), "_enabled": True,
                 "_spriteFrame": {"__uuid__": frame_id}, "_sizeMode": 0})
    operation = {"op": "add_component", "node": {"id": 1}, "type": "cc.PhysicsChainCollider"}
    actions = [{"frame": 3, "op": "ai-prompt", "text": "添加链状碰撞组件"},
               {"frame": 5, "op": "ai-test-begin"},
               {"frame": 9, "op": "ai-test-call", "tool": "prefab_apply_operations", "args": {"operations": [operation]}}]
    for name, uuid, expected in [
        ("sprite_alpha", frame_id, [(-12.5, 12.5), (-12.5, -37.5), (27.5, -37.5), (7.5, -27.5), (7.5, 2.5), (37.5, 2.5)]),
        ("sprite_rotated", rotated_id, [(-12.5, 12.5), (-12.5, -27.5), (-2.5, -7.5), (27.5, -7.5), (37.5, -37.5), (37.5, 12.5)]),
        ("sprite_rgb", rgb_id, [(-12.5, 12.5), (-12.5, -27.5), (37.5, -17.5), (37.5, 12.5)]),
    ]:
        data[3]["_spriteFrame"] = {"__uuid__": uuid}
        report, before, after = ui.run(args.exe, name, actions, data=data, frames=18)
        assert before == after
        result = next(e["result"] for e in report["events"] if e["op"] == "ai-test-call")
        assert result["ok"], result
        chain = next(c for c in report["document"] if c["__type__"] == "cc.PhysicsChainCollider")
        actual = [(p["x"], p["y"]) for p in chain["points"]]
        assert actual == expected, (name, actual)
    print("PASS editor chain points match Creator for RGBA, rotated and RGB SpriteFrames")


if __name__ == "__main__":
    main()
