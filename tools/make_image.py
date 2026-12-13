#!/usr/bin/env python3
"""Bakes a picture into an LVGL image for the knob: knob_starter/main/images/<name>.c

    python3 tools/make_image.py <picture> <name> <width>      (needs Pillow)

The panel takes big-endian RGB565, and LVGL renders LV_COLOR_FORMAT_RGB565_SWAPPED directly
(sdkconfig.defaults), so the image is in that format too: LVGL copies it to the screen with no
conversion. The screens are black, so the picture's transparency is blended onto black here and
the image needs no alpha channel (2 bytes a pixel). Transparent edges are cropped first; the
height follows from the width.

    LV_IMAGE_DECLARE(car);
    lv_image_set_src(img, &car);
"""
import sys
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent


def bake(src, name, width):
    im = Image.open(src).convert("RGBA")
    box = im.getchannel("A").point(lambda a: 255 if a > 8 else 0).getbbox()
    if box:
        im = im.crop(box)
    height = round(im.height * width / im.width)
    im = im.resize((width, height), Image.LANCZOS)
    black = Image.new("RGBA", im.size, (0, 0, 0, 255))
    rgb = Image.alpha_composite(black, im).convert("RGB")

    data = bytearray()
    px = rgb.tobytes()
    for i in range(0, len(px), 3):
        r, g, b = px[i], px[i + 1], px[i + 2]
        v = ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5 | ((b * 31 + 127) // 255)
        data += bytes((v >> 8, v & 0xFF))           # big-endian: RGB565_SWAPPED

    rows = [", ".join(f"0x{b:02x}" for b in data[i:i + 16]) for i in range(0, len(data), 16)]
    out = ROOT / "knob_starter/main/images" / f"{name}.c"
    out.parent.mkdir(exist_ok=True)
    out.write_text(
        f"/* {name}: {width} x {height}, LV_COLOR_FORMAT_RGB565_SWAPPED, blended onto black.\n"
        f" * Made by tools/make_image.py from {Path(src).name}; run it again to change it. */\n"
        "#include \"lvgl.h\"\n\n"
        f"static const uint8_t {name}_map[] = {{\n    " + ",\n    ".join(rows) + "\n};\n\n"
        f"const lv_image_dsc_t {name} = {{\n"
        "    .header.magic = LV_IMAGE_HEADER_MAGIC,\n"
        "    .header.cf = LV_COLOR_FORMAT_RGB565_SWAPPED,\n"
        f"    .header.w = {width},\n"
        f"    .header.h = {height},\n"
        f"    .header.stride = {width * 2},\n"
        f"    .data_size = sizeof {name}_map,\n"
        f"    .data = {name}_map,\n"
        "};\n")
    print(f"{out.relative_to(ROOT)}: {width} x {height}, {len(data)} bytes")
    return rgb


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    bake(sys.argv[1], sys.argv[2], int(sys.argv[3]))
