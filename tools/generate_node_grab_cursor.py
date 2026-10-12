"""Build the editor's embedded closed-hand cursor at 100%, 150% and 200% DPI."""
from pathlib import Path
import struct
from PIL import Image, ImageDraw


def hand(size):
    # A code-drawn, white closed hand with dark knuckles and a folded thumb.
    factor = 4
    image = Image.new("RGBA", (size * factor, size * factor))
    draw = ImageDraw.Draw(image)
    unit = size * factor / 32
    def points(values):
        return [(round(x * unit), round(y * unit)) for x, y in values]
    outline = [(8, 15), (8, 12), (9, 10), (11, 10), (12, 11), (12, 10),
               (14, 9), (16, 10), (18, 9), (20, 10), (20, 12), (22, 11),
               (24, 13), (24, 19), (23, 21), (21, 23), (21, 26),
               (12, 26), (12, 23), (9, 21), (6, 18), (6, 16), (7, 15)]
    draw.polygon(points(outline), fill="white")
    draw.line(points(outline + [outline[0]]), fill="#202020", width=round(unit), joint="curve")
    for line in [[(12, 11), (12, 15)], [(16, 11), (16, 15)], [(20, 12), (20, 16)],
                 [(12, 15), (14, 16), (16, 15), (18, 16), (20, 16), (22, 17)],
                 [(8, 15), (10, 14), (17, 18), (16, 20), (14, 20), (11, 18)],
                 [(12, 23), (21, 23)]]:
        draw.line(points(line), fill="#202020", width=round(unit), joint="curve")
    return image.resize((size, size), Image.Resampling.LANCZOS)


def bitmap(image):
    size = image.width
    pixels = image.load()
    rgba = bytearray()
    mask = bytearray()
    stride = ((size + 31) // 32) * 4
    for y in reversed(range(size)):
        row = bytearray(stride)
        for x in range(size):
            r, g, b, a = pixels[x, y]
            rgba.extend((b, g, r, a))
            if not a:
                row[x // 8] |= 0x80 >> (x % 8)
        mask.extend(row)
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0,
                         len(rgba) + len(mask), 0, 0, 0, 0)
    return header + rgba + mask


if __name__ == "__main__":
    sizes = (32, 48, 64)
    images = [bitmap(hand(size)) for size in sizes]
    offset = 6 + 16 * len(sizes)
    directory = bytearray(struct.pack("<HHH", 0, 2, len(sizes)))
    for size, data in zip(sizes, images):
        directory.extend(struct.pack("<BBBBHHII", size, size, 0, 0,
                                     size // 2, size // 2, len(data), offset))
        offset += len(data)
    target = Path(__file__).resolve().parents[1] / "gui_imgui/resources/node_grab.cur"
    target.write_bytes(directory + b"".join(images))
    print(target)
