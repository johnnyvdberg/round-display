#!/usr/bin/env python3
"""Bakes the Radar cover's picture: knob_starter/main/images/radar_cover.{png,c}

    python3 tools/make_radar_cover.py [--zoom 17]           (needs numpy and Pillow)

The home screen's Radar cover is a still of the scope: home's water and coast from
knob_starter/main/radar/radar_map.bin (tools/make_radar_map.py) at one zoom, zoomed out far
enough to show the coast (zoom 17: 47.6 NM from home to the edge), in the radar's own colours,
with its range rings, compass and the large airports. Nothing is fetched or drawn at run time:
the knob shows it as an image. Run it again after make_radar_map.py (another home), then build.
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
sys.path.insert(0, str(ROOT / "tools"))
import make_image  # noqa: E402

# radar_ui.c's colours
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
    pal = np.array([mix(mix(LAND, WATER, (i // 4) / 3), COAST, (i % 4) / 3) for i in range(16)], np.uint8)
    idx = unrle(b[offs[a.zoom]:offs[a.zoom + 1]], size * size).reshape(size, size)
    base = Image.fromarray(pal[idx], "RGB")

    # rings, compass, airports and home, drawn large and scaled down for smooth edges
    big = Image.new("RGBA", (size * SS, size * SS), (0, 0, 0, 0))
    d = ImageDraw.Draw(big)
    C = c * SS
    step = next(s for s in (0.5, 1, 2, 5, 10, 20, 25, 50, 100) if s * ppn >= 50)   # radar_ui.c's rule
    dist = step
    while dist * ppn < c - 4:
        r = dist * ppn * SS
        d.ellipse([C - r, C - r, C + r, C + r], outline=RING, width=SS)
        dist += step
    for deg in range(0, 360, 5):
        t = math.radians(deg)
        ln = 9 if deg % 90 == 0 else 6 if deg % 30 == 0 else 3
        r0, r1 = (c - 1) * SS, (c - 1 - ln) * SS
        d.line([C + math.sin(t) * r0, C - math.cos(t) * r0, C + math.sin(t) * r1, C - math.cos(t) * r1],
               fill=RING, width=SS)
    for alat, alon, kind in apts:
        if kind != 0:
            continue
        x, y = xy(lat0, lon0, alat, alon)
        if math.hypot(x, y) * ppn > c - 16:
            continue
        px, py, r = C + x * ppn * SS, C - y * ppn * SS, 2.5 * SS
        d.ellipse([px - r, py - r, px + r, py + r], fill=AIRPORT)
    r = 4 * SS
    d.ellipse([C - r, C - r, C + r, C + r], fill=ACCENT)
    over = big.resize((size, size), Image.LANCZOS)
    img = Image.alpha_composite(base.convert("RGBA"), over)

    # the round screen: black outside it
    mask = Image.new("L", (size * SS, size * SS), 0)
    ImageDraw.Draw(mask).ellipse([0, 0, size * SS - 1, size * SS - 1], fill=255)
    black = Image.new("RGBA", (size, size), (0, 0, 0, 255))
    img = Image.composite(img, black, mask.resize((size, size), Image.LANCZOS)).convert("RGB")
    img.save(PNG)
    make_image.bake(PNG, "radar_cover", size)
    print(f"{PNG.name}: zoom {a.zoom}, {range_nm:.1f} NM to the edge, rings every {step:g} NM")


if __name__ == "__main__":
    main()
