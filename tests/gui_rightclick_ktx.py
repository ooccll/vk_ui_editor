"""Compare the installed right-click EXE with both GUI conversion entry points."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import uuid
import winreg

from PIL import Image
import gui_atlas_tools as atlas
from gui_texture_meta import assert_texture_meta


def registry_snapshot():
    result = {}
    for name in ("Jx3KMUIGenAtlas", "Jx3KMUIGenKtx"):
        for prefix in ("Directory\\shell", "Directory\\Background\\shell", "SystemFileAssociations\\.png\\shell"):
            key = prefix + "\\" + name + "\\command"
            with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, key) as handle:
                result[key] = winreg.QueryValue(handle, "")
    return result


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=atlas.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    parser.add_argument("--runner", type=Path, default=atlas.ROOT / "gui_imgui/build/atlas_tool_install_test.exe")
    parser.add_argument("--source", type=Path, default=atlas.REAL_TOOLS.parents[3] / "client/mui/Texture/18Congratulation/Img18Congratulation.png")
    args = parser.parse_args()
    before = registry_snapshot()
    command = before["SystemFileAssociations\\.png\\shell\\Jx3KMUIGenKtx\\command"]
    assert command.startswith('"') and command.endswith('"%1"'), command
    converter = Path(command.split('"')[1]).resolve()
    assert converter == (atlas.REAL_TOOLS / "TexUnpacker/PNGToKTX.exe").resolve()
    assert args.source.is_file(), args.source
    source_hash = digest(args.source)
    atlas.OUT = atlas.ROOT / "tests/out/gui_rightclick_ktx" / uuid.uuid4().hex[:8]
    atlas.GAME = atlas.OUT / "中文工程"
    atlas.TOOLS = atlas.GAME / "tools/CocosCreator/project/Tools"
    atlas.PROJECT = atlas.TOOLS.parent
    atlas.MUI = atlas.GAME / "client/mui"
    atlas.SOURCE = atlas.OUT / "输入图片"
    atlas.PREFABS = atlas.PROJECT / "assets/Prefab"
    atlas.fixture()
    reference = atlas.OUT / "右键基准"
    reference.mkdir()
    shutil.copyfile(args.source, reference / args.source.name)
    Image.new("RGBA", (37, 23), (120, 40, 220, 97)).save(reference / "透明中文图片.png")
    inputs = sorted(reference.glob("*.png"))
    for png in inputs:
        environment = os.environ.copy()
        environment.update(PREFAB_RIGHTCLICK_TEST_EXE=str(converter), PREFAB_RIGHTCLICK_TEST_INPUT=str(png))
        subprocess.run([str(args.runner.resolve()), "--convert"], env=environment, check=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
        assert png.with_suffix(".ktx").is_file()
    assert set(p.suffix for p in reference.iterdir()) == {".png", ".ktx"}
    texture = atlas.MUI / "Texture/一致性"
    resource = atlas.MUI / "Resource/一致性"
    texture.mkdir(parents=True)
    resource.mkdir(parents=True)
    report = atlas.run(args.exe, "texture_rightclick_parity", [
        {"frame": 2, "op": "atlas-editor-open", "directory": str(texture)},
        {"frame": 10, "op": "atlas-add-files", "paths": [str(p) for p in inputs]},
        {"frame": 12, "op": "atlas-browser-wait"},
        {"frame": 14, "op": "atlas-start"},
        {"frame": 16, "op": "atlas-wait"},
    ], frames=24)
    assert report["atlas"]["result"]["ok"], report["atlas"]
    converted = atlas.backend(args.exe, "resource_rightclick_parity", atlas.setup(2, resource, inputs, pack=False))
    assert converted["result"]["ok"], converted
    assert Path(converted["result"]["tool"]).resolve() == converter
    hashes = []
    for png in inputs:
        name = png.with_suffix(".ktx").name
        expected = digest(reference / name)
        assert digest(texture / name) == digest(resource / name) == expected, name
        assert digest(texture / png.name) == digest(png)
        with Image.open(png) as image:
            assert_texture_meta(texture / png.name, *image.size)
        assert digest(atlas.PROJECT / "Resource/一致性" / png.name) == digest(png)
        hashes.append({"file": name, "sha256": expected, "bytes": (reference / name).stat().st_size})
    expected_names = {p.name for p in reference.iterdir()}
    expected_names |= {p.name + ".meta" for p in reference.iterdir()}
    assert {p.name for p in texture.iterdir()} == expected_names
    assert sorted(p.name for p in resource.iterdir()) == sorted(p.with_suffix(".ktx").name for p in inputs)
    assert digest(args.source) == source_hash
    assert registry_snapshot() == before, "right-click registration changed"
    (atlas.OUT / "parity.json").write_text(json.dumps(hashes, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS exact right-click KTX SHA-256 parity, Texture META present, original PNG and registry unchanged", hashes, flush=True)


if __name__ == "__main__":
    main()
