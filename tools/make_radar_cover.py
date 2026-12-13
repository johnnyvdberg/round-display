#!/usr/bin/env python3
"""Bakes the Radar cover's picture: knob_starter/main/images/radar_cover.{c,png}

    python3 tools/make_radar_cover.py [--zoom 17]           (needs numpy and Pillow)

The home screen's Radar cover is a still of the scope: home's water and coast from
knob_starter/main/radar/radar_map.bin (tools/make_radar_map.py) at one zoom, zoomed out far
enough to show the coast (zoom 17: 47.6 NM from home to the edge), in the radar's own colours,
with its range rings, compass and the large airports. Nothing is fetched or drawn at run time.

It is kept as colour roles, one byte a pixel, not colours: the water as the map keeps it
(cover 0-3 * 4 + coast 0-3) and over it a ring, an airport or home at a third, two thirds or
all of it (role = water * 10 + over; over 0 = nothing, else 1 + kind * 3 + level - 1).
palette.c colours it for the palette chosen in Settings, so a new palette needs no new bake.
The PNG beside it is a look at it in the first palette (Teal). Run this again after
make_radar_map.py (another home), then build.
"""
import argparse
import math
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
MAP = ROOT / "knob_starter/main/radar/radar_map.bin"
PNG = ROOT / "knob_starter/main/images/radar_cover.png"
OUT = ROOT / "knob_starter/main/images/radar_cover.c"

# palette.c's first palette, for the PNG only
LAND, WATER, COAST = (0, 0, 0), (0x0B, 0x1A, 0x1E), (0x3A, 0x54, 0x56)
RING, ACCENT, AIRPORT = (0x2E, 0x2C, 0x29), (0x5F, 0xD4, 0xCC), (0x8F, 0x8A, 0x83)
R_NM = 6371008.8 / 1852.0
SS = 4                                  # overlay supersampling


def mix(a, b, t):
    return tuple(round(a[k] + (b[k] - a[k]) * t) for k in range(3))


def read_map(path):
    b = path.read_bytes()
    magic, ver, n_apt, n_rwy, n_zoom, size, per_double, lat, lon, _rad, zmin, n_centre, _ = \
        struct.unpack_from("<4sHHHHHHiiHHHH", b, 0)
    if magic != b"RMAP" or ver != 3:
        sys.exit(f"{path}: not a version 3 radar map")
    apts = []
    for i in range(n_apt):
        alat, alon, _e, _r, _n, kind = struct.unpack_from("<iihHBB", b, 32 + 48 * i)
        apts.append((alat / 1e6, alon / 1e6, kind))
    at = 32 + 48 * n_apt + 32 * n_rwy + 32 * n_centre
    offs = struct.unpack_from(f"<{n_centre * n_zoom + 1}I", b, at)
    return b, size, n_zoom, per_double, zmin / 10, lat / 1e6, lon / 1e6, apts, offs


def unrle(data, n):
    out = np.zeros(n, np.uint8)
    i = k = 0
    while i < len(data) and k < n:
        v, run = data[i] >> 4, data[i] & 15
        i += 1
        if run == 15:
            run = 16 + data[i]
            i += 1
        else:
            run += 1
        out[k:k + run] = v
        k += run
    return out


def xy(lat0, lon0, lat, lon):
    """radar_geo.h's geo_xy: NM east and north of home"""
    r = math.radians
    p, dl = r(lat), r(lon - lon0)
    sl, cl = math.sin(r(lat0)), math.cos(r(lat0))
    cc = max(-1.0, min(1.0, sl * math.sin(p) + cl * math.cos(p) * math.cos(dl)))
    c = math.acos(cc)
    k = 1.0 if c < 1e-9 else c / math.sin(c)
    return (k * math.cos(p) * math.sin(dl) * R_NM,
            k * (cl * math.sin(p) - sl * math.cos(p) * math.cos(dl)) * R_NM)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zoom", type=int, default=17, help="the map's zoom level (default 17)")
    a = ap.parse_args()
    b, size, n_zoom, per_double, zmin, lat0, lon0, apts, offs = read_map(MAP)
    if not 0 <= a.zoom < n_zoom:
        sys.exit(f"--zoom: 0 to {n_zoom - 1}")
    range_nm = zmin * 2 ** (a.zoom / per_double)
    ppn = size / 2 / range_nm
    c = size / 2

    # home's water: the bake's 16 shades, cover * 4 + coast (as radar_ui.c maps them)
    idx = unrle(b[offs[a.zoom]:offs[a.zoom + 1]], size * size).reshape(size, size)

    # rings and compass, airports, home: a layer each, drawn large and scaled down for smooth edges
    layers = [Image.new("L", (size * SS, size * SS), 0) for _ in range(3)]
    d, da, dh = (ImageDraw.Draw(im) for im in layers)
    C = c * SS
    step = next(s for s in (0.5, 1, 2, 5, 10, 20, 25, 50, 100) if s * ppn >= 50)   # radar_ui.c's rule
    dist = step
    while dist * ppn < c - 4:
        r = dist * ppn * SS
        d.ellipse([C - r, C - r, C + r, C + r], outline=255, width=SS)
        dist += step
    for deg in range(0, 360, 5):
        t = math.radians(deg)
        ln = 9 if deg % 90 == 0 else 6 if deg % 30 == 0 else 3
        r0, r1 = (c - 1) * SS, (c - 1 - ln) * SS
        d.line([C + math.sin(t) * r0, C - math.cos(t) * r0, C + math.sin(t) * r1, C - math.cos(t) * r1],
               fill=255, width=SS)
    for alat, alon, kind in apts:
        if kind != 0:
            continue
        x, y = xy(lat0, lon0, alat, alon)
        if math.hypot(x, y) * ppn > c - 16:
            continue
        px, py, r = C + x * ppn * SS, C - y * ppn * SS, 2.5 * SS
        da.ellipse([px - r, py - r, px + r, py + r], fill=255)
    r = 4 * SS
    dh.ellipse([C - r, C - r, C + r, C + r], fill=255)
    alpha = np.stack([np.asarray(im.resize((size, size), Image.BOX), np.int32) for im in layers])

    # a role per pixel: the strongest layer over the water, in thirds; outside the round screen, land
    kind = alpha.argmax(0)
    level = (alpha.max(0) * 3 + 127) // 255
    roles = idx.astype(np.int32) * 10 + np.where(level > 0, 1 + kind * 3 + level - 1, 0)
    yy, xx = np.mgrid[0:size, 0:size]
    roles[(xx - c + 0.5) ** 2 + (yy - c + 0.5) ** 2 > c * c] = 0
    roles = roles.astype(np.uint8)

    # the look, in the first palette
    lut = []
    for role in range(160):
        w, o = divmod(role, 10)
        col = mix(mix(LAND, WATER, (w // 4) / 3), COAST, (w % 4) / 3)
        if o:
            col = mix(col, (RING, AIRPORT, ACCENT)[(o - 1) // 3], ((o - 1) % 3 + 1) / 3)
        lut.append(col)
    Image.fromarray(np.array(lut, np.uint8)[roles], "RGB").save(PNG)

    data = roles.tobytes()
    rows = [", ".join(str(v) for v in data[i:i + 32]) for i in range(0, len(data), 32)]
    OUT.write_text(
        f"/* radar_cover: {size} x {size} colour roles, one byte a pixel (palette.c colours them).\n"
        " * Made by tools/make_radar_cover.py; run it again to change it. */\n"
        "#include <stdint.h>\n\n"
        f"const uint8_t radar_cover_roles[{size * size}] = {{\n    " + ",\n    ".join(rows) + "\n};\n")
    print(f"{OUT.relative_to(ROOT)}: {len(data)} bytes")
    print(f"{PNG.name}: zoom {a.zoom}, {range_nm:.1f} NM to the edge, rings every {step:g} NM")


if __name__ == "__main__":
    main()
