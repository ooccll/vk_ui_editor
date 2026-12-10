"""Verify DX scan preferences and visible assets across isolated GUI processes."""
import argparse
import json
import os
from pathlib import Path
import plistlib
from tempfile import TemporaryDirectory

from PIL import Image

import gui_inspector_edit as ui
from gui_atlas_tools import junction
from gui_dx_button import act
from gui_list_view import hover_click
from gui_workspace_loading import ready, write


RULES = {
    "enabled": True,
    "directories": ["tExTuRe/sKiP", "Texture/PlainFile"],
    "suffixes": [
        {"directory": "uIaTlAs/sCoPe", "suffix": ".JSON"},
        {"directory": "Texture/Suffix", "suffix": ".PNG"},
    ],
}
SPRITES = {
    "base": ("Texture/Main.png", (32, 91, 217, 255)),
    "directory": ("Texture/Skip/deep/Hidden.png", (219, 41, 57, 255)),
    "prefix": ("Texture/SkipSibling/Kept.png", (93, 214, 55, 255)),
    "extension": ("Texture/Suffix/Hidden.PnG", (231, 142, 32, 255)),
    "json_directory": ("UIAtlas/Scope/Archive.JSON/Kept.png", (136, 62, 193, 255)),
    "atlas": ("UIAtlas/Scope/Atlas.plist", (43, 173, 168, 255)),
}
IDS = {name: f"a9300000-0000-4000-8000-{index:012d}"
       for index, name in enumerate((*SPRITES, "ignored_json", "outside_json", "json_meta", "skip_meta", "plain"), 1)}
FILTERED = {"directory", "extension", "ignored_json", "skip_meta"}


def texture(path, name, color, *, atlas=False):
    path.parent.mkdir(parents=True, exist_ok=True)
    png = path.with_suffix(".png") if atlas else path
    Image.new("RGBA", (32, 32), color).save(png, "PNG")
    frame_id = IDS[name]
    png_id = frame_id.replace("-8000-", "-8100-")
    frame = {"uuid": frame_id, "importer": "sprite-frame", "width": 32, "height": 32,
             "rawWidth": 32, "rawHeight": 32, "trimX": 0, "trimY": 0, "rawTextureUuid": png_id}
    write(png.with_name(png.name + ".meta"), {
        "uuid": png_id, "importer": "texture", "type": "raw" if atlas else "sprite",
        "subMetas": {} if atlas else {png.stem: frame},
    })
    if atlas:
        path.write_bytes(plistlib.dumps({
            "frames": {"Kept.png": {"frame": "{{0,0},{32,32}}", "offset": "{0,0}", "rotated": False,
                                      "sourceColorRect": "{{0,0},{32,32}}", "sourceSize": "{32,32}"}},
            "metadata": {"format": 2, "size": "{32,32}", "textureFileName": png.name},
        }))
        write(path.with_name(path.name + ".meta"), {
            "uuid": frame_id.replace("-8000-", "-8200-"), "importer": "sprite-atlas",
            "rawTextureUuid": png_id, "subMetas": {"Kept.png": frame},
        })


def sidecar(path, identifier, importer):
    write(path.with_name(path.name + ".meta"), {"uuid": IDS[identifier], "importer": importer})


def project(root, *, dx=True):
    ui.PROJECT = root / "Tools/CocosCreator" / ("project_hd" if dx else "project")
    ui.PREFABS = ui.PROJECT / "assets/Fixtures"
    ui.PREFABS.mkdir(parents=True)
    write(ui.PROJECT / "project.json", {"version": "2.4.9", **({"ui_solution": "hd"} if dx else {})})


def dx_data(root):
    project(root)
    write(ui.PROJECT / "settings/creator-luacpp-support.json", {"path": "../../../JX3Native/ui"})
    product = root / "JX3Native/ui"
    for name in ("Texture", "UIAtlas", "Fonts"):
        target = product / name
        target.mkdir(parents=True)
        junction(ui.PROJECT / "assets" / name, target)
    for name, (relative, color) in SPRITES.items():
        texture(product / relative, name, color, atlas=name == "atlas")

    for relative, name in (("UIAtlas/Scope/Ignore.JsOn", "ignored_json"),
                           ("UIAtlas/Other/Keep.json", "outside_json")):
        source = product / relative
        write(source, {"fixture": True})
        sidecar(source, name, "json")
    sidecar(product / "UIAtlas/Scope/Archive.JSON", "json_meta", "folder")
    sidecar(product / "Texture/Skip", "skip_meta", "folder")
    plain = product / "Texture/PlainFile"
    plain.write_text("A directory rule must not hide a regular file with that name.", encoding="utf-8")
    sidecar(plain, "plain", "text")

    rules_path = ui.PROJECT / "packages/creator-luacpp-support/resource-scan-filter.json"
    write(rules_path, RULES)
    children = list(range(2, 2 + len(SPRITES) * 2, 2))
    data = [{"__type__": "cc.Prefab", "data": ui.ref(1)}, ui.node("Scan filter", children=children)]
    for slot, (index, name) in enumerate(zip(children, SPRITES)):
        child = ui.node(name, parent=1, components=(index + 1,))
        child["_contentSize"].update(width=32, height=32)
        child["_trs"]["array"][0] = (slot - 2.5) * 42
        data += [child, {"__type__": "cc.Sprite", "node": ui.ref(index), "_enabled": True,
                         "_spriteFrame": {"__uuid__": IDS[name]}, "_type": 0, "_sizeMode": 0,
                         "_isTrimmedMode": True}]
    return data, rules_path, product


def assert_colors(path, hidden):
    with Image.open(path) as image:
        colors = {rgba for count, rgba in image.convert("RGBA").getcolors(maxcolors=65536) if count >= 64}
    for name, (_, rgba) in SPRITES.items():
        assert (rgba in colors) == (name not in hidden), (path, name, rgba)


def inspect(exe, name, data, *, flip=False, active=False, enabled=False, invalid=False, title_close=False):
    image = ui.OUT / f"{name}_preview.png"
    actions = [ready(1)] + hover_click(5, "menu-tools") + hover_click(11, "dx-resource-scan-filter")
    if flip:
        actions += hover_click(18, "dx-scan-filter-enabled")
    actions += [act(26, "preview-save", path=str(image))]
    if title_close:
        actions += [act(27, "layout-checkpoint")] + hover_click(30, "dx-scan-filter-title-close")
    report, before, after = ui.run(exe, name, actions, data=data, frames=34,
                                  extra=("--preview-renderer", "cpu"))
    assert before == after and report["document"] == data and not report["dirty"], name
    controls = report["controls"]
    if title_close:
        assert "dx-scan-filter-close" not in controls, name
        controls = next(event["controls"] for event in report["events"] if event["op"] == "layout-checkpoint")
    close = controls["dx-scan-filter-close"]
    open_rules = controls["dx-scan-filter-open-rules"]
    title = controls["dx-scan-filter-title-close"]
    assert open_rules[2] < close[0] and abs(close[2] - title[2]) < 24, controls
    state = report["dxResourceScanFilter"]
    assert state["active"] is active and state["enabled"] is enabled, (name, state)
    assert bool(state["error"]) is invalid, (name, state)
    hidden = FILTERED if active else set()
    found = set(state["choiceUuids"])
    assert {name for name, uuid in IDS.items() if uuid not in found} == hidden, (name, state)
    assert_colors(image, hidden)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=ui.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="dx-resource-scan-") as temp:
        root = Path(temp)
        ui.OUT = root
        os.environ["LOCALAPPDATA"] = str(root / "app-data")
        os.environ["PREFAB_TEST_DISABLE_SFX_WARMUP"] = "1"
        os.environ["PREFAB_PREVIEW_BRIDGE_RUNTIME_DIR"] = str(root / "bridge")
        exe = args.exe.resolve()

        data, rules_path, product = dx_data(root / "primary")
        original_assets = {path: path.read_bytes() for path in product.rglob("*") if path.is_file()}
        inspect(exe, "dx_scan_filter_default", data, title_close=True)
        inspect(exe, "dx_scan_filter_enable_next_launch", data, flip=True, enabled=True)
        inspect(exe, "dx_scan_filter_after_restart", data, active=True, enabled=True)

        write(rules_path, {**RULES, "directories": ["Texture/../Escape"]})
        inspect(exe, "dx_scan_filter_invalid_fallback", data, enabled=True, invalid=True)
        write(rules_path, {**RULES, "enabled": False})
        inspect(exe, "dx_scan_filter_creator_rules_off", data, enabled=True)
        write(rules_path, RULES)
        inspect(exe, "dx_scan_filter_disable_next_launch", data, flip=True, active=True)
        inspect(exe, "dx_scan_filter_restored_full_scan", data)
        assert all(path.read_bytes() == content for path, content in original_assets.items())

        project(root / "vk", dx=False)
        actions = [ready(1)] + hover_click(5, "menu-tools")
        report, before, after = ui.run(exe, "vk_scan_filter_entry_absent", actions, data=data)
        assert before == after and "menu-prefab-usage" in report["controls"], report["controls"]
        assert "dx-resource-scan-filter" not in report["controls"]


if __name__ == "__main__":
    main()
