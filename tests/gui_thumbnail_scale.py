"""Both browsers render native-size thumbnails, shrinking only overflowing images."""
import argparse
import json
from pathlib import Path
import uuid

from PIL import Image, ImageChops
import gui_atlas_editor as atlas
import gui_inspector_edit as reference


COLOR = (80, 120, 180)
SIZES = {"tiny": (16, 12), "small": (48, 24), "square": (96, 96),
         "wide": (400, 16), "tall": (16, 400), "large": (320, 240)}


def create_image(path, name, size):
    image = Image.new("RGB", size, COLOR)
    if name == "tiny":
        for y in range(size[1]):
            for x in range(size[0]):
                if (x + y) % 2:
                    image.putpixel((x, y), (200, 60, 40))
    image.save(path)


def colored_bounds(shot, rect):
    box = tuple(round(v) for v in rect)
    crop = shot.crop(box)
    r, g, b = ImageChops.difference(crop, Image.new("RGB", crop.size, COLOR)).split()
    mask = ImageChops.lighter(ImageChops.lighter(r, g), b).point(lambda v: 255 if v == 0 else 0)
    bounds = mask.getbbox()
    assert bounds, rect
    return (box[0] + bounds[0], box[1] + bounds[1], box[0] + bounds[2], box[1] + bounds[3])


def check_image(shot, source, area, bounds, size, pixel_tolerance=1):
    width, height = size
    fit = min(1, (area[2] - area[0]) / width, (area[3] - area[1]) / height)
    assert abs(bounds[2] - bounds[0] - width * fit) <= pixel_tolerance, (area, bounds, size)
    assert abs(bounds[3] - bounds[1] - height * fit) <= pixel_tolerance, (area, bounds, size)
    assert abs(bounds[0] + bounds[2] - area[0] - area[2]) <= 2, (area, bounds)
    assert abs(bounds[1] + bounds[3] - area[1] - area[3]) <= 2, (area, bounds)
    if size == SIZES["tiny"]:
        actual = shot.crop(tuple(round(v) for v in bounds))
        assert actual.size == size
        assert ImageChops.difference(actual, Image.open(source).convert("RGB")).getbbox() is None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, default=atlas.ROOT / "gui_imgui/build/vk_ui_editor_debug.exe")
    exe = parser.parse_args().exe.resolve()
    project = atlas.OUT / "ThumbnailScaleProject/tools/CocosCreator/project"
    (project / "assets/Prefab").mkdir(parents=True, exist_ok=True)
    folder = project / "UIAtlas2/Images"
    folder.mkdir(parents=True, exist_ok=True)
    for name, size in SIZES.items():
        create_image(folder / (name + ".png"), name, size)

    reference.OUT = reference.ROOT / "tests/out/gui_thumbnail_scale_reference"
    reference.PROJECT = reference.OUT / "project"
    reference.PREFABS = reference.PROJECT / "assets/Prefab"
    reference.PREFABS.mkdir(parents=True, exist_ok=True)
    (reference.PROJECT / "settings").mkdir(exist_ok=True)
    (reference.PROJECT / "settings/project.json").write_text("{}", encoding="utf-8")
    ids = {}
    for name, size in SIZES.items():
        source = reference.PROJECT / "assets" / (name + ".png")
        create_image(source, name, size)
        ids[name] = str(uuid.uuid5(uuid.NAMESPACE_URL, "thumbnail-native-" + name))
        texture = str(uuid.uuid5(uuid.NAMESPACE_URL, "thumbnail-native-texture-" + name))
        source.with_suffix(".png.meta").write_text(json.dumps({"uuid": texture, "importer": "texture",
            "subMetas": {name: {"uuid": ids[name], "rawTextureUuid": texture, "sprite": name,
                "width": size[0], "height": size[1], "rawWidth": size[0], "rawHeight": size[1],
                "trimX": 0, "trimY": 0, "rotated": False}}}), encoding="utf-8")

    for scale in (1, 1.5, 2):
        for grid in (True, False):
            name = f"native_{scale}_{'grid' if grid else 'list'}"
            viewport = {"frame": 1, "op": "viewport-size", "width": 1600 * scale, "height": 1000 * scale}
            data = atlas.run(exe, "atlas_" + name, [viewport,
                {"frame": 2, "op": "atlas-editor-open", "directory": str(folder)},
                {"frame": 3, "op": "atlas-browser-wait"},
                {"frame": 6, "op": "atlas-view", "grid": grid, "thumbnailSize": 96}],
                frames=60, extra=("--ui-scale", str(scale)), project=project)
            shot = Image.open(atlas.OUT / ("atlas_" + name + ".png")).convert("RGB")
            for image_name, size in SIZES.items():
                source = folder / (image_name + ".png")
                tile = data["controls"]["atlas-thumbnail:" + str(source)]
                side = tile[2] - tile[0] - 18 * scale if grid else 48 * scale
                x = tile[0] + 9 * scale if grid else tile[0] + 4 * scale
                y = tile[1] + 4 * scale if grid else (tile[1] + tile[3] - side) / 2
                area = (x, y, x + side, y + side)
                check_image(shot, source, area, colored_bounds(shot, area), size)

            actions = [viewport, {"frame": 2, "op": "scroll", "y": 9000}]
            actions += reference.click(4, "12:/_spriteFrame:choose")
            if not grid:
                actions += reference.click(100, "reference-list")
            data, before, after = reference.run(exe, "reference_" + name, actions, scale=scale, frames=130)
            assert before == after and not data["dirty"]
            shot = Image.open(reference.OUT / ("reference_" + name + ".png")).convert("RGB")
            for image_name, size in SIZES.items():
                area = data["controls"]["asset-thumbnail-area:" + ids[image_name]]
                check_image(shot, reference.PROJECT / "assets" / (image_name + ".png"), area,
                    data["controls"]["asset-thumbnail:" + ids[image_name]], size, pixel_tolerance=0.01)
    print("PASS native thumbnail pixels, aspect fit, centering, grid/list and DPI scaling", flush=True)


if __name__ == "__main__":
    main()
