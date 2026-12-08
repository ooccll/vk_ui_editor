"""Smoke test for the Cocos Creator 2.4 AnimationClip preview path."""

import argparse
import base64
import json
import subprocess
import tempfile
from pathlib import Path


PNG_1X1 = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+a0eUAAAAASUVORK5CYII="
)


def write(path: Path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(value, bytes):
        path.write_bytes(value)
    else:
        path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def fixture(root: Path, project_name="project"):
    project = root / project_name
    prefab = project / "assets" / "Prefab" / "Animated.prefab"
    texture = project / "assets" / "Textures" / "pixel.png"
    texture_uuid = "10000000-0000-4000-8000-000000000001"
    sprite_uuid = "10000000-0000-4000-8000-000000000002"
    clip_uuid = "10000000-0000-4000-8000-000000000003"
    write(texture, PNG_1X1)
    write(texture.with_suffix(".png.meta"), {
        "uuid": texture_uuid,
        "importer": "texture",
        "type": "sprite",
        "subMetas": {"pixel": {"uuid": sprite_uuid, "importer": "sprite-frame",
                                  "rawTextureUuid": texture_uuid, "width": 1, "height": 1,
                                  "rawWidth": 1, "rawHeight": 1, "trimX": 0, "trimY": 0,
                                  "offsetX": 0, "offsetY": 0, "rotated": False}},
    })
    write(project / "assets" / "Animation" / "Move.anim", {
        "__type__": "cc.AnimationClip", "_name": "Move", "_duration": 1,
        "sample": 60, "speed": 1, "wrapMode": 1,
        "curveData": {"paths": {"Child": {"props": {
            "x": [{"frame": 0, "value": 0}, {"frame": 1, "value": 100}]
        }}}}, "events": [],
    })
    write(project / "assets" / "Animation" / "Move.anim.meta", {"uuid": clip_uuid, "importer": "animation-clip"})
    write(prefab, [
        {"__type__": "cc.Prefab", "data": {"__id__": 1}},
        {"__type__": "cc.Node", "_name": "Root", "_active": True,
         "_trs": {"array": [0, 0, 0, 0, 0, 0, 1, 1, 1, 1]},
         "_contentSize": {"width": 100, "height": 100}, "_anchorPoint": {"x": .5, "y": .5},
         "_children": [{"__id__": 2}], "_components": []},
        {"__type__": "cc.Node", "_name": "Child", "_active": True, "_parent": {"__id__": 1},
         "_trs": {"array": [0, 0, 0, 0, 0, 0, 1, 1, 1, 1]},
         "_contentSize": {"width": 1, "height": 1}, "_anchorPoint": {"x": .5, "y": .5},
         "_children": [], "_components": [{"__id__": 3}]},
        {"__type__": "cc.Sprite", "node": {"__id__": 2}, "_enabled": True,
         "_spriteFrame": {"__uuid__": sprite_uuid}, "_sizeMode": 0},
    ])
    return prefab, clip_uuid


def render(exe: Path, prefab: Path, clip: str, out: Path, time: float):
    result = subprocess.run([
        str(exe), "render", str(prefab), "--out", str(out), "--animation", clip,
        "--animation-time", str(time), "--no-text", "--pretty",
    ], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise AssertionError(result.stdout or result.stderr)
    payload = json.loads(result.stdout)
    assert payload["ok"] and out.is_file(), payload
    return out.read_bytes()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=Path("prefab_preview_c++.exe"))
    args = parser.parse_args()
    args.exe = args.exe.resolve()
    with tempfile.TemporaryDirectory(prefix="prefab-animation-") as temp:
        prefab, clip_uuid = fixture(Path(temp))
        first = render(args.exe, prefab, clip_uuid, Path(temp) / "first.png", 0.0)
        middle = render(args.exe, prefab, clip_uuid, Path(temp) / "middle.png", 0.5)
        assert first != middle, "AnimationClip 中间帧没有改变渲染结果"
    print("[OK] AnimationClip 解析、UUID 查找、曲线采样和渲染通过")


if __name__ == "__main__":
    main()
