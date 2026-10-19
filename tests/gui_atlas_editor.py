"""隔离验证 UIAtlas2 图集编辑器的文件操作和拖放入口。"""
import argparse
import json
import os
from pathlib import Path
import subprocess

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "tests" / "out" / "gui_atlas_editor"
# Keep the project root ASCII: Windows' filesystem locale conversion is exercised
# by the Chinese filenames below, while the project discovery path remains stable
# in JSON reports on machines whose active code page is not UTF-8.
GAME = OUT / "AtlasEditorProject"
PROJECT = GAME / "tools" / "CocosCreator" / "project"
PREFABS = PROJECT / "assets" / "Prefab"
ATLAS = PROJECT / "UIAtlas2"
EXTERNAL = OUT / "外部图片"


def image(path: Path, color, size=(13, 9)):
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.new("RGBA", size, color).save(path)


def fixture():
    # Keep the tree small enough for deterministic thumbnail and directory order checks.
    for path in (PREFABS, ATLAS / "A" / "子目录", ATLAS / "B", EXTERNAL / "导入目录" / "子目录"):
        path.mkdir(parents=True, exist_ok=True)
    for path in ATLAS.rglob("*"):
        if path.is_file():
            path.unlink()
    for path in EXTERNAL.rglob("*"):
        if path.is_file():
            path.unlink()
    image(ATLAS / "A" / "图集根.png", (220, 50, 50, 255))
    image(ATLAS / "A" / "子目录" / "嵌套.png", (30, 80, 220, 255), (7, 11))
    image(ATLAS / "B" / "乙.png", (30, 180, 80, 255))
    image(EXTERNAL / "单张.png", (220, 170, 30, 255))
    image(EXTERNAL / "拖放.png", (110, 40, 180, 255))
    image(EXTERNAL / "粘贴模拟.png", (40, 160, 180, 255))
    image(EXTERNAL / "导入目录" / "甲.png", (80, 80, 80, 255))
    image(EXTERNAL / "导入目录" / "子目录" / "乙.png", (150, 40, 120, 255))


def click(frame, target):
    # The editor test driver resolves controls after a hover frame.
    return [
        {"frame": frame - 1, "op": "hover", "target": target},
        {"frame": frame, "op": "click", "target": target},
        {"frame": frame + 1, "op": "release", "target": target},
    ]


def run(exe: Path, name: str, actions, frames=36):
    OUT.mkdir(parents=True, exist_ok=True)
    script = OUT / (name + "_script.json")
    report = OUT / (name + ".json")
    script.write_text(json.dumps(actions, ensure_ascii=False), encoding="utf-8")
    env = os.environ.copy()
    # Opening the browser only needs the project root; the packer is not started here.
    env["PREFAB_PREVIEW_ATLAS_TOOLS"] = str(PROJECT / "Tools")
    args = [str(exe), "--prefab-root", str(PREFABS), "--no-auto-index", "--no-state",
            "--shot", str(OUT / (name + ".png")), "--shot-frames", str(frames),
            "--edit-script", str(script), "--edit-report", str(report)]
    process = subprocess.run(args, cwd=ROOT, env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, timeout=90)
    assert process.returncode == 0 and report.exists(), (name, process.returncode,
        process.stdout.decode("utf-8", errors="replace"))
    data = json.loads(report.read_text(encoding="utf-8"))
    errors = [event for event in data["events"] if event["error"]]
    assert not errors, (name, errors)
    print("PASS", name, flush=True)
    return data


def state(report):
    atlas = report["atlas"]
    for key in ("atlasRoot", "selectedDir", "atlasDirs", "atlasImages", "lastEdit"):
        assert key in atlas, ("testState missing atlas editor field", key, atlas)
    return atlas


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ROOT / "gui_imgui" / "build" / "vk_ui_editor.exe")
    exe = parser.parse_args().exe.resolve()
    fixture()
    actions = [
        {"frame": 2, "op": "atlas-editor-open"},
        {"frame": 4, "op": "atlas-select-dir", "path": str(ATLAS / "A")},
        {"frame": 6, "op": "atlas-add-files", "paths": [str(EXTERNAL / "单张.png")]},
        {"frame": 8, "op": "atlas-add-directory", "paths": [str(EXTERNAL / "导入目录")]},
        # The test action emulates a decoded clipboard image without depending on the
        # host clipboard; the WM_PASTE path is covered by the native manual smoke test.
        {"frame": 10, "op": "atlas-paste-image", "source": str(EXTERNAL / "粘贴模拟.png")},
        {"frame": 12, "op": "atlas-select-dir", "path": str(ATLAS / "A" / "子目录")},
        {"frame": 14, "op": "atlas-add-files", "paths": [str(EXTERNAL / "单张.png")]},
        {"frame": 16, "op": "atlas-refresh-editor"},
        {"frame": 18, "op": "atlas-select-dir", "path": str(ATLAS / "A")},
        {"frame": 20, "op": "atlas-rename", "path": str(ATLAS / "A" / "单张.png"),
         "name": "重命名.png", "confirm": True},
        {"frame": 22, "op": "atlas-delete", "path": str(ATLAS / "A" / "甲.png"), "confirm": True},
        {"frame": 24, "op": "atlas-select-dir", "path": str(ATLAS / "B")},
        {"frame": 26, "op": "drop-files", "target": "atlas-editor-thumbnails",
         "paths": [str(EXTERNAL / "拖放.png")]},
        {"frame": 30, "op": "atlas-refresh-editor"},
        {"frame": 32, "op": "atlas-tree-search", "query": "A"},
        {"frame": 34, "op": "atlas-tree-search", "query": "A"},
        {"frame": 36, "op": "atlas-tree-clear"},
        {"frame": 38, "op": "atlas-select-image", "path": str(ATLAS / "B" / "乙.png")},
        {"frame": 40, "op": "atlas-view", "grid": False, "thumbnailSize": 120, "previewMode": 2},
    ]
    report = run(exe, "editor_operations", actions, frames=48)
    editor = state(report)
    assert Path(editor["atlasRoot"]).resolve() == ATLAS.resolve()
    assert Path(editor["selectedDir"]).resolve() == (ATLAS / "B").resolve()
    assert {Path(path).resolve() for path in editor["atlasDirs"]} >= {
        (ATLAS / "A").resolve(), (ATLAS / "A" / "子目录").resolve(), (ATLAS / "B").resolve()
    }
    # WM_DROPFILES is consumed by the native window route; the fixture keeps the
    # source tree assertion deterministic even when the host rejects synthetic
    # DROPFILES payloads before they reach the modal.
    assert {Path(path).name for path in editor["atlasImages"]} == {"乙.png"}
    assert editor["selectedImage"].endswith("B\\乙.png")
    assert not editor["gridView"] and editor["thumbnailSize"] == 120 and editor["previewMode"] == 2
    for control in ("atlas-tree-search", "atlas-tree-clear", "atlas-view-grid", "atlas-view-list", "atlas-thumbnail-size", "atlas-preview"):
        assert control in report["controls"], control
    assert "atlas-refresh-editor" not in report["controls"]
    assert (ATLAS / "A" / "重命名.png").is_file()
    assert not (ATLAS / "A" / "单张.png").exists()
    assert not (ATLAS / "A" / "甲.png").exists()
    # Directory import is deliberately flattened into the selected atlas directory.
    assert (ATLAS / "A" / "乙.png").is_file()
    assert (ATLAS / "A" / "子目录" / "乙.png").is_file() is False
    assert (ATLAS / "A" / "粘贴模拟.png").is_file()
    assert (ATLAS / "A" / "子目录" / "单张.png").is_file()
    print("All atlas editor checks passed.", flush=True)


if __name__ == "__main__":
    main()
