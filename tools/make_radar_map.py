#!/usr/bin/env python3
"""Builds knob_starter/main/radar/radar_map.bin: the radar's airports, runways and water.

    pip install shapely numpy pillow
    python3 tools/make_radar_map.py [--src DIR] [--lat 51.8492 --lon 4.2436 --radius 175] [--preview DIR]

The map is made for one centre, Abbenbroek by default: the scope is drawn around it, and every zoom
level's water is a picture baked here, so the device does no map geometry at all. For another home,
run it again with --lat and --lon (and build the firmware again).

Sources, downloaded into --src unless they are there already (again when the centre changes):
  OurAirports    airports.csv, runways.csv (public domain)       https://ourairports.com/data/
  OpenStreetMap  natural=coastline ways in the circle, and within WATER_NM of the centre the rivers,
                 lakes and harbour basins (natural=water), through the Overpass API
                 (ODbL: (c) OpenStreetMap contributors)          https://www.openstreetmap.org/copyright
  Natural Earth  ne_10m_lakes, the big lakes further out (public domain) https://www.naturalearthdata.com/
The water is built with shapely (GEOS): the sea from the coastline, unioned with the inland water,
then baked and generalized per zoom level (see the comment on ZOOMS).

File layout, little-endian (radar_map.h reads it):
  header   'RMAP' u32 magic, u16 version 2, u16 n_apt, u16 n_rwy, u16 n_zoom, u16 size_px,
           u16 zooms a doubling, i32 centre lat, i32 centre lon (microdegrees), u16 radius_nm,
           u16 closest zoom (NM x 10), u32 0                                        (32 B)
  airport  i32 lat, i32 lon, i16 elev_ft, u16 first_rwy, u8 n_rwy, u8 kind (0 large,
           1 medium, 2 small), char ident[4], char iata[3], u8 0, char name[24]      (48 B)
  runway   i32 le lat, i32 le lon, i32 he lat, i32 he lon, i16 le_elev_ft, u16 length_ft,
           char le_id[4], char he_id[4], u8 hard, u8 width_m, u16 0                  (32 B)
  zooms    u32 offset[n_zoom + 1] from the start of the file, then each zoom's water picture,
           run-length coded 4-bit pixels (see the comment on ZOOMS)
"""
import argparse
import csv
import json
import math
import struct
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "knob_starter/main/radar/radar_map.bin"
URLS = {
    "airports.csv": "https://davidmegginson.github.io/ourairports-data/airports.csv",
    "runways.csv": "https://davidmegginson.github.io/ourairports-data/runways.csv",
    "lakes10.geojson": "https://raw.githubusercontent.com/nvkelso/natural-earth-vector/master/geojson/ne_10m_lakes.geojson",
}
NM = 1852.0
R_NM = 6371008.8 / NM
KINDS = {"large_airport": 0, "medium_airport": 1, "small_airport": 2}
HARD = ("ASP", "CON", "PEM", "BIT", "TAR", "ASPH", "CONC", "PAVED", "PAV", "MAC", "BITU")
TILE_DEG = 1.0
TILE_MIN = 0.25
WATER_NM = 45              # inland water only this close: further out the zoom is too wide for it


def dist_nm(lat1, lon1, lat2, lon2):
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp, dl = p2 - p1, math.radians(lon2 - lon1)
    a = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2 * R_NM * math.asin(min(1.0, math.sqrt(a)))


OVERPASS = ["https://maps.mail.ru/osm/tools/overpass/api/interpreter", "https://overpass-api.de/api/interpreter",
            "https://overpass.kumi.systems/api/interpreter", "https://overpass.private.coffee/api/interpreter"]


def fetch(src, lat0, lon0, radius):
    src.mkdir(parents=True, exist_ok=True)
    centre = json.dumps({"lat": float(lat0), "lon": float(lon0), "radius": float(radius), "water_nm": WATER_NM})
    if (src / "centre.json").exists() and (src / "centre.json").read_text() != centre:
        print("new centre: asking Overpass again")
        for f in src.glob("osm_*.json"):
            f.unlink()
    (src / "centre.json").write_text(centre)
    for name, url in URLS.items():
        if not (src / name).exists():
            print("downloading", url)
            urllib.request.urlretrieve(url, src / name)
    water = '["natural"="water"]["water"~"^(river|lake|lagoon|reservoir|basin|harbour)$"]'
    layers = {
        "osm_coast.json": ('way["natural"="coastline"]({bb});', radius),
        "osm_water.json": (f"(way{water}({{bb}});relation{water}({{bb}}););", WATER_NM),
    }
    for name, (q, r) in layers.items():
        if not (src / name).exists():
            overpass_tiles(src, name, q, lat0, lon0, r)


def overpass_tiles(src, name, q, lat0, lon0, r_nm):
    """q in TILE_DEG squares over the circle (one big ask is more than the public servers take),
    each kept in src/tiles as it comes, then merged into src/name. A square a server won't
    answer is asked again as four smaller ones."""
    tiles = src / "tiles"
    tiles.mkdir(exist_ok=True)
    dlat, dlon = r_nm / 60, r_nm / 60 / math.cos(math.radians(lat0))
    elements = {}

    def tile(la, lo, size):
        near_lat, near_lon = min(max(lat0, la), la + size), min(max(lon0, lo), lo + size)
        if dist_nm(lat0, lon0, near_lat, near_lon) > r_nm:
            return
        f = tiles / f"{name[:-5]}_{la:+.3f}_{lo:+.3f}_{size:g}.json"
        if not f.exists():
            bb = f"{la:.4f},{lo:.4f},{la + size:.4f},{lo + size:.4f}"
            data = overpass(f"[out:json][timeout:300];{q.format(bb=bb)}out geom;", f.name, 6 if size > TILE_MIN else 16)
            if data is None:
                if size <= TILE_MIN:
                    sys.exit("no Overpass server answered: try again later (what came is kept)")
                for k in range(4):
                    tile(la + (k // 2) * size / 2, lo + (k % 2) * size / 2, size / 2)
                return
            f.write_bytes(data)
        for e in json.loads(f.read_text(encoding="utf-8"))["elements"]:
            elements[(e["type"], e["id"])] = e

    la = math.floor((lat0 - dlat) / TILE_DEG) * TILE_DEG
    while la < lat0 + dlat:
        lo = math.floor((lon0 - dlon) / TILE_DEG) * TILE_DEG
        while lo < lon0 + dlon:
            tile(la, lo, TILE_DEG)
            lo += TILE_DEG
        la += TILE_DEG
    (src / name).write_text(json.dumps({"elements": list(elements.values())}), encoding="utf-8")


def overpass(q, what, attempts):
    for attempt in range(attempts):
        url = OVERPASS[attempt % len(OVERPASS)]
        try:
            print("asking", url.split("/")[2], "for", what)
            data = urllib.request.urlopen(urllib.request.Request(
                url, data=urllib.parse.urlencode({"data": q}).encode()), timeout=400).read()
            if b'"elements"' in data[:400]:
                return data
            print("  busy, trying again")
        except OSError as e:
            print("  failed:", e)
        time.sleep(5)
    return None


def num(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def e6(v):
    return int(round(v * 1e6))


def text(s, n):
    """at most n bytes of UTF-8, not cutting a character, zero padded"""
    b = s.encode("utf-8", "ignore")
    while len(b) > n:
        s = s[:-1]
        b = s.encode("utf-8", "ignore")
    return b.ljust(n, b"\0")


def offset(lat, lon, brg_deg, d_nm):
    """the point d_nm from (lat, lon) on a bearing (short distances)"""
    b = math.radians(brg_deg)
    dlat = d_nm * math.cos(b) / 60.0
    dlon = d_nm * math.sin(b) / (60.0 * math.cos(math.radians(lat)))
    return lat + dlat, lon + dlon


def airports(src, lat0, lon0, radius):
    rwys = {}
    with open(src / "runways.csv", newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            if r["closed"] == "1":
                continue
            rwys.setdefault(r["airport_ref"], []).append(r)
    out = []
    with open(src / "airports.csv", newline="", encoding="utf-8") as f:
        for a in csv.DictReader(f):
            kind = KINDS.get(a["type"])
            lat, lon = num(a["latitude_deg"]), num(a["longitude_deg"])
            if kind is None or lat is None or dist_nm(lat0, lon0, lat, lon) > radius:
                continue
            rw = []
            for r in rwys.get(a["id"], []):
                le = (num(r["le_latitude_deg"]), num(r["le_longitude_deg"]))
                he = (num(r["he_latitude_deg"]), num(r["he_longitude_deg"]))
                length = num(r["length_ft"]) or 0
                if None in le or None in he:
                    # no ends given: lay it out from the airport's position and the heading
                    hdg = num(r["le_heading_degT"])
                    if hdg is None:
                        ident = r["le_ident"].rstrip("LRC")
                        hdg = num(ident) * 10 if ident.isdigit() else None
                    if hdg is None or length < 300:
                        continue
                    half = length * 0.3048 / NM / 2
                    le = offset(lat, lon, hdg + 180, half)
                    he = offset(lat, lon, hdg, half)
                if not length:
                    length = dist_nm(*le, *he) * NM / 0.3048
                if length < 300:
                    continue
                surf = r["surface"].upper()
                hard = surf.startswith(HARD) or "ASPH" in surf or "CONC" in surf
                width_m = min(255, int(round((num(r["width_ft"]) or 0) * 0.3048)))
                rw.append((le, he, int(num(r["le_elevation_ft"]) or num(a["elevation_ft"]) or 0), int(length),
                           r["le_ident"][:4], r["he_ident"][:4], hard, width_m))
            if not rw:
                continue
            # small fields only with a usable strip: the radar is about traffic, not every farm strip
            if kind == 2 and not any(x[6] or x[3] >= 1500 for x in rw):
                continue
            out.append(dict(lat=lat, lon=lon, elev=int(num(a["elevation_ft"]) or 0), kind=kind,
                            ident=(a["icao_code"] or a["gps_code"] or a["ident"])[:4],
                            iata=a["iata_code"][:3], name=a["name"], rw=rw))
    out.sort(key=lambda a: (a["kind"], a["ident"]))      # big ones first: drawn and labelled first
    return out


# ---- water ---------------------------------------------------------------------------------
# Prebaked: one picture of the water for each zoom level, made here once so the device only has to
# unpack it into its background when the zoom changes. Each level is the zoom's 360 x 360 px view of
# the centre, drawn at SS times the size and cleaned up the way map makers generalize a delta:
#   closing  (grow, shrink)  fills strips of land under OPEN_PX px wide: groynes, dams, quays
#   opening  (shrink, grow)  drops channels under OPEN_PX px wide: ditches, the narrowest arms
# then scaled down into 4 steps of water cover and 4 of coast line (a 1 px stroke along the edge):
# a pixel is a 4-bit index cover * 4 + coast, and the device maps the 16 to its colours.
# A level is run-length coded: a byte (index << 4 | n) is n + 1 pixels of index for n < 15;
# n = 15 is followed by a byte e, for 16 + e pixels. Runs go on across rows.
ZOOMS = 25                 # zoom z shows 2.5 * 2^(z / 4) NM from the centre to the edge
ZOOM_MIN_NM = 2.5
PER_DOUBLE = 4
SIZE = 360
SS = 4
OPEN_PX = 1.0
WATER_SHADES = 4
COAST_SHADES = 4


def zoom_nm(z):
    return ZOOM_MIN_NM * 2 ** (z / PER_DOUBLE)


class Aeqd:
    """azimuthal equidistant projection around the centre, in metres: true range and bearing,
    as the device projects"""

    def __init__(self, lat0, lon0):
        self.p0, self.l0 = math.radians(lat0), math.radians(lon0)
        self.r = R_NM * NM

    def fwd(self, lon, lat):
        import numpy as np
        p, dl = np.radians(lat), np.radians(lon) - self.l0
        cc = np.clip(math.sin(self.p0) * np.sin(p) + math.cos(self.p0) * np.cos(p) * np.cos(dl), -1, 1)
        c = np.arccos(cc)
        k = np.where(c < 1e-12, 1.0, c / np.where(c < 1e-12, 1.0, np.sin(c)))
        x = k * np.cos(p) * np.sin(dl)
        y = k * (math.cos(self.p0) * np.sin(p) - math.sin(self.p0) * np.cos(p) * np.cos(dl))
        return x * self.r, y * self.r

    def inv(self, x, y):
        import numpy as np
        rho = np.hypot(x, y)
        c = rho / self.r
        rs = np.where(rho < 1e-9, 1.0, rho)
        lat = np.arcsin(np.clip(np.cos(c) * math.sin(self.p0) + y * np.sin(c) * math.cos(self.p0) / rs, -1, 1))
        lon = self.l0 + np.arctan2(x * np.sin(c), rho * math.cos(self.p0) * np.cos(c) - y * math.sin(self.p0) * np.sin(c))
        return np.degrees(lon), np.degrees(lat)


def _xy(proj, pts):
    import numpy as np
    a = np.asarray(pts, dtype=float)
    x, y = proj.fwd(a[:, 0], a[:, 1])
    return np.column_stack([x, y])


def sea(src, proj, clip_m):
    """the sea inside the circle: the OSM coastline, cut to the circle and split into faces; a face
    is sea when the coastline has it on its right (OSM draws coastlines with the land on the left)"""
    import numpy as np
    import shapely
    from shapely.geometry import LineString, Point
    osm = json.loads((src / "osm_coast.json").read_text(encoding="utf-8"))
    disc = Point(0, 0).buffer(clip_m, quad_segs=64)
    ways = [LineString(_xy(proj, [(p["lon"], p["lat"]) for p in w["geometry"]]))
            for w in osm["elements"] if w.get("geometry") and len(w["geometry"]) > 1]
    # noded together with the circle (not cut to it first: then the cut ends miss the circle by a
    # rounding error and nothing splits); the faces outside the circle are dropped
    faces = [f for f in shapely.get_parts(shapely.polygonize(
        shapely.get_parts(shapely.union_all(ways + [disc.exterior]))))
             if disc.contains(f.representative_point())]
    tree = shapely.STRtree(faces)
    votes = np.zeros(len(faces))
    for w in ways:                              # a point just right (+) and left (-) of each segment
        c = np.asarray(w.coords)
        if len(c) < 2:
            continue
        a, b = c[:-1], c[1:]
        d = b - a
        ln = np.hypot(d[:, 0], d[:, 1])
        ok = (ln > 2) & (np.hypot(*((a + b) / 2).T) < clip_m)
        if not ok.any():
            continue
        mid, n = ((a + b) / 2)[ok], np.column_stack([d[ok, 1], -d[ok, 0]]) / ln[ok, None]
        for sgn in (1, -1):
            pts = shapely.points(mid + sgn * 0.5 * n)
            idx = tree.query(pts, predicate="within")
            np.add.at(votes, idx[1], sgn)
    return shapely.union_all([f for f, v in zip(faces, votes) if v > 0])


def _rings(members):
    import shapely
    from shapely.geometry import LineString
    lines = [LineString(m) for m in members if len(m) > 1]
    return shapely.polygonize(shapely.get_parts(shapely.union_all(lines))) if lines else None


def inland(src, proj, lat0, clip_m):
    """OSM rivers, lakes and harbour basins within WATER_NM, and Natural Earth's big lakes further out"""
    import shapely
    from shapely.geometry import Polygon
    polys = []
    for e in json.loads((src / "osm_water.json").read_text(encoding="utf-8"))["elements"]:
        try:
            if e["type"] == "way" and e.get("geometry") and len(e["geometry"]) > 3:
                g = Polygon(_xy(proj, [(p["lon"], p["lat"]) for p in e["geometry"]]))
            elif e["type"] == "relation":
                ms = e.get("members", [])
                outer = _rings([_xy(proj, [(p["lon"], p["lat"]) for p in m["geometry"]])
                                for m in ms if m.get("geometry") and m.get("role") != "inner"])
                inner = _rings([_xy(proj, [(p["lon"], p["lat"]) for p in m["geometry"]])
                                for m in ms if m.get("geometry") and m.get("role") == "inner"])
                if outer is None:
                    continue
                g = outer if inner is None else shapely.difference(outer, inner)
            else:
                continue
        except (ValueError, shapely.errors.GEOSException):
            continue
        g = shapely.make_valid(g)
        if not g.is_empty:
            polys.append(g)
    for feat in json.loads((src / "lakes10.geojson").read_text(encoding="utf-8"))["features"]:
        g = feat["geometry"]
        if not g:
            continue
        for poly in [g["coordinates"]] if g["type"] == "Polygon" else g["coordinates"] if g["type"] == "MultiPolygon" else []:
            if abs(poly[0][0][1] - lat0) > 4:
                continue
            shell = _xy(proj, poly[0])
            if min(math.hypot(x, y) for x, y in shell) > clip_m:
                continue
            polys.append(shapely.make_valid(Polygon(shell, [_xy(proj, h) for h in poly[1:]])))
    return shapely.union_all(polys)


def bake(water, range_nm):
    """one zoom level's 4-bit picture, as bytes (SIZE * SIZE, row by row): see the comment on ZOOMS"""
    import numpy as np
    import shapely
    from PIL import Image, ImageDraw, ImageFilter
    n = SIZE * SS
    m_px = range_nm * NM / (SIZE / 2) / SS            # metres a supersampled pixel
    half = (SIZE / 2 + 2) * SS * m_px
    w = shapely.clip_by_rect(water, -half, -half, half, half).simplify(m_px / 2, preserve_topology=True)
    img = Image.new("L", (n, n), 0)
    dr = ImageDraw.Draw(img)
    to_px = lambda c: [(n / 2 + x / m_px, n / 2 - y / m_px) for x, y in c]
    # a part inside another's hole has the smaller shell: biggest shells first, each with its holes
    parts = [g for g in shapely.get_parts(w) if g.geom_type == "Polygon"]
    for g in sorted(parts, key=lambda g: -shapely.area(shapely.Polygon(g.exterior))):
        dr.polygon(to_px(g.exterior.coords), fill=255)
        for h in g.interiors:
            dr.polygon(to_px(h.coords), fill=0)
    k = 2 * round(OPEN_PX * SS / 2) + 1               # odd filter size: OPEN_PX across
    img = img.filter(ImageFilter.MaxFilter(k)).filter(ImageFilter.MinFilter(k))   # closing
    img = img.filter(ImageFilter.MinFilter(k)).filter(ImageFilter.MaxFilter(k))   # opening
    e = SS + 1                                        # the coast: 1 px band across the edge
    edge = np.asarray(img.filter(ImageFilter.MaxFilter(e)), np.float32) - np.asarray(img.filter(ImageFilter.MinFilter(e)), np.float32)
    down = lambda a: a.reshape(SIZE, SS, SIZE, SS).mean(axis=(1, 3)) / 255
    cover = np.rint(down(np.asarray(img, np.float32)) * (WATER_SHADES - 1)).astype(np.uint8)
    coast = np.rint(np.clip(down(edge) * 1.6, 0, 1) * (COAST_SHADES - 1)).astype(np.uint8)
    yy, xx = np.mgrid[0:SIZE, 0:SIZE] + 0.5 - SIZE / 2
    outside = np.hypot(xx, yy) > SIZE / 2 + 1         # the screen is round
    idx = cover * COAST_SHADES + coast
    idx[outside] = 0
    return idx


def rle(idx):
    flat = idx.reshape(-1)
    out = bytearray()
    i = 0
    while i < len(flat):
        j = i
        while j < len(flat) and flat[j] == flat[i] and j - i < 16 + 255:
            j += 1
        run = j - i
        out += bytes([flat[i] << 4 | (run - 1)]) if run < 16 else bytes([flat[i] << 4 | 15, run - 16])
        i = j
    return bytes(out)


def unrle(data):
    import numpy as np
    out = []
    i = 0
    while i < len(data):
        v, n = data[i] >> 4, data[i] & 15
        i += 1
        if n == 15:
            n = 16 + data[i]
            i += 1
        else:
            n += 1
        out += [v] * n
    return np.asarray(out, np.uint8).reshape(SIZE, SIZE)


PREVIEW = {"land": (0, 0, 0), "water": (11, 26, 30), "coast": (58, 84, 86)}


def preview(idx, path):
    """the level as the device paints it with the PREVIEW colours"""
    import numpy as np
    from PIL import Image
    c, k = (idx // COAST_SHADES) / (WATER_SHADES - 1), (idx % COAST_SHADES) / (COAST_SHADES - 1)
    land, water, coast = (np.asarray(PREVIEW[x], np.float32) for x in ("land", "water", "coast"))
    rgb = land * (1 - c[..., None]) + water * c[..., None]
    rgb = rgb * (1 - k[..., None]) + coast * k[..., None]
    Image.fromarray(np.rint(rgb).astype(np.uint8)).save(path)


def water_levels(src, lat0, lon0, radius, previews=None):
    """every zoom level's picture, coded"""
    import shapely
    proj = Aeqd(lat0, lon0)
    clip = min(radius, zoom_nm(ZOOMS - 1) + 5) * NM
    print("water: building the sea and inland water")
    water = shapely.union_all([sea(src, proj, clip), inland(src, proj, lat0, clip)])
    out = []
    for z in range(ZOOMS):
        idx = bake(water, zoom_nm(z))
        data = rle(idx)
        assert (unrle(data) == idx).all()
        out.append(data)
        print(f"  zoom {z:2} ({zoom_nm(z):6.1f} NM): {len(data) / 1024:5.1f} KB")
        if previews:
            previews.mkdir(parents=True, exist_ok=True)
            preview(idx, previews / f"zoom{z:02}.png")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", type=Path, default=ROOT / "tools/.radar_src")
    ap.add_argument("--lat", type=float, default=51.8492)     # Abbenbroek
    ap.add_argument("--lon", type=float, default=4.2436)
    ap.add_argument("--radius", type=float, default=175)
    ap.add_argument("--out", type=Path, default=OUT)
    ap.add_argument("--preview", type=Path, help="also write each zoom level's water as a PNG here")
    a = ap.parse_args()
    fetch(a.src, a.lat, a.lon, a.radius)
    apts = airports(a.src, a.lat, a.lon, a.radius)
    levels = water_levels(a.src, a.lat, a.lon, a.radius, a.preview)
    n_rwy = sum(len(x["rw"]) for x in apts)
    if len(apts) > 65535 or n_rwy > 65535:
        sys.exit("too much for the format: make --radius smaller")
    b = bytearray(struct.pack("<4sHHHHHHiiHHI", b"RMAP", 2, len(apts), n_rwy, len(levels), SIZE, PER_DOUBLE,
                              e6(a.lat), e6(a.lon), int(a.radius), round(ZOOM_MIN_NM * 10), 0))
    first = 0
    for x in apts:
        b += struct.pack("<iihHBB4s3sx24sxx", e6(x["lat"]), e6(x["lon"]), x["elev"], first, len(x["rw"]), x["kind"],
                         text(x["ident"], 4), text(x["iata"], 3), text(x["name"], 24))
        first += len(x["rw"])
    for x in apts:
        for le, he, elev, length, lid, hid, hard, width in x["rw"]:
            b += struct.pack("<iiiihH4s4sBBH", e6(le[0]), e6(le[1]), e6(he[0]), e6(he[1]), elev, min(65535, length),
                             text(lid, 4), text(hid, 4), int(hard), width, 0)
    at = len(b) + 4 * (len(levels) + 1)
    for lv in levels:
        b += struct.pack("<I", at)
        at += len(lv)
    b += struct.pack("<I", at)
    for lv in levels:
        b += lv
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_bytes(bytes(b))
    print(f"{a.out.relative_to(ROOT)}: {len(apts)} airports ({sum(x['kind'] < 2 for x in apts)} large/medium), "
          f"{n_rwy} runways, {len(levels)} water levels ({sum(map(len, levels)) / 1024:.0f} KB), {len(b) / 1024:.0f} KB")


if __name__ == "__main__":
    main()
