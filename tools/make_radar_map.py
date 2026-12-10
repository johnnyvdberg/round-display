#!/usr/bin/env python3
"""Builds knob_starter/main/radar/radar_map.bin: the radar's airports, runways and water.

    pip install shapely numpy pillow
    python3 tools/make_radar_map.py [--src DIR] [--lat 51.8492 --lon 4.2436 --radius 175]
                                    [--centres EHRD,EHAM=Schiphol,...] [--preview DIR]

The map is made for home, Abbenbroek by default, and for each airport in --centres: the scope can
be centred on any of them, and every zoom level's water is a picture baked here for each centre (in
its own projection, so north is up and ranges are true there too), so the device does no map
geometry at all. For another home, run it again with --lat and --lon (and build the firmware again).

Sources, downloaded into --src unless they are there already:
  OurAirports    airports.csv, runways.csv (public domain)       https://ourairports.com/data/
  OpenFreeMap    vector tiles of OpenStreetMap in the OpenMapTiles schema: their water layer
                 (sea, rivers, lakes, docks) as polygons, already simplified for each tile zoom
                 (ODbL: (c) OpenMapTiles (c) OpenStreetMap contributors)  https://openfreemap.org/
Each zoom level takes the tiles whose zoom matches its scale (see tile_zoom), so the delta is as
detailed as its pixels and no more; shapely (GEOS) joins them, and bake() smooths the picture.

File layout, little-endian (radar_map.h reads it):
  header   'RMAP' u32 magic, u16 version 3, u16 n_apt, u16 n_rwy, u16 n_zoom, u16 size_px,
           u16 zooms a doubling, i32 home lat, i32 home lon (microdegrees), u16 radius_nm,
           u16 closest zoom (NM x 10), u16 n_centre, u16 0                          (32 B)
  airport  i32 lat, i32 lon, i16 elev_ft, u16 first_rwy, u8 n_rwy, u8 kind (0 large,
           1 medium, 2 small), char ident[4], char iata[3], u8 0, char name[24]      (48 B)
  runway   i32 le lat, i32 le lon, i32 he lat, i32 he lon, i16 le_elev_ft, u16 length_ft,
           char le_id[4], char he_id[4], u8 hard, u8 width_m, u16 0                  (32 B)
  centre   char ident[4] ("HOME" for the first, home), i32 lat, i32 lon, char name[20]   (32 B)
  zooms    u32 offset[n_centre * n_zoom + 1] from the start of the file (centre c's zoom z at
           c * n_zoom + z), then each picture, run-length coded 4-bit pixels (see ZOOMS)
"""
import argparse
import csv
import gzip
import json
import math
import struct
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "knob_starter/main/radar/radar_map.bin"
URLS = {
    "airports.csv": "https://davidmegginson.github.io/ourairports-data/airports.csv",
    "runways.csv": "https://davidmegginson.github.io/ourairports-data/runways.csv",
}
TILEJSON = "https://tiles.openfreemap.org/planet"
AGENT = {"User-Agent": "knob-radar-map/1.0 (one-off map bake)"}
WATER_CLASSES = {b"ocean", b"lake", b"river", b"dock"}   # not ponds and swimming pools
TILE_MAX = 14              # OpenFreeMap's closest tile zoom
NM = 1852.0
R_NM = 6371008.8 / NM
KINDS = {"large_airport": 0, "medium_airport": 1, "small_airport": 2}
# the airports the scope can be centred on, besides home: IDENT or IDENT=name on the knob
CENTRES = ("EHRD=Rotterdam The Hague,EHAM=Schiphol,EBAW=Antwerp,EHEH=Eindhoven,EBBR=Brussels,"
           "EBOS=Ostend-Bruges,EGLL=London Heathrow,EGKK=London Gatwick,EGSS=London Stansted,"
           "EGGW=London Luton,EGLC=London City,EGMC=London Southend")
SMALL_NM = 60              # small airfields this close to a centre (home: --radius); they show under 20 NM
HARD = ("ASP", "CON", "PEM", "BIT", "TAR", "ASPH", "CONC", "PAVED", "PAV", "MAC", "BITU")


def dist_nm(lat1, lon1, lat2, lon2):
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp, dl = p2 - p1, math.radians(lon2 - lon1)
    a = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2 * R_NM * math.asin(min(1.0, math.sqrt(a)))


def get(url, attempts=5):
    for attempt in range(attempts):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=AGENT), timeout=60) as r:
                data = r.read()
            return gzip.decompress(data) if data[:2] == b"\x1f\x8b" else data
        except urllib.error.HTTPError as e:
            if e.code in (204, 404):            # no tile there: nothing in it
                return b""
            err = e
        except OSError as e:
            err = e
        print(f"  {url}: {err}, trying again")
        time.sleep(2 * (attempt + 1))
    sys.exit(f"{url} did not answer: try again later (what came is kept)")


def fetch(src):
    src.mkdir(parents=True, exist_ok=True)
    for name, url in URLS.items():
        if not (src / name).exists():
            print("downloading", url)
            (src / name).write_bytes(get(url))


class Tiles:
    """OpenFreeMap's tiles, kept in src/omt/<release>/z/x/y.pbf as they come. The release is the
    one the server names now; offline, the newest one already kept."""

    def __init__(self, src):
        self.root = src / "omt"
        try:
            with urllib.request.urlopen(urllib.request.Request(TILEJSON, headers=AGENT), timeout=30) as r:
                self.url = json.load(r)["tiles"][0]
            release = self.url.rstrip("/").split("/")[-4]
        except (OSError, ValueError, KeyError, IndexError) as e:
            kept = sorted(p.name for p in self.root.glob("*") if p.is_dir())
            if not kept:
                sys.exit(f"{TILEJSON}: {e}, and no tiles kept in {self.root}")
            release, self.url = kept[-1], None
        self.dir = self.root / release
        self.fetched = 0

    def get(self, z, x, y):
        f = self.dir / str(z) / str(x) / f"{y}.pbf"
        if not f.exists():
            if self.url is None:
                sys.exit(f"tile {z}/{x}/{y} is not kept and the server cannot be reached")
            f.parent.mkdir(parents=True, exist_ok=True)
            f.write_bytes(get(self.url.format(z=z, x=x, y=y)))
            self.fetched += 1
        return f.read_bytes()


def _varint(b, i):
    v = s = 0
    while True:
        c = b[i]
        i += 1
        v |= (c & 0x7F) << s
        s += 7
        if c < 0x80:
            return v, i


def _fields(b):
    """a protobuf message's (field, value): bytes for length-delimited, int for varints"""
    i = 0
    while i < len(b):
        key, i = _varint(b, i)
        wire = key & 7
        if wire == 0:
            v, i = _varint(b, i)
        elif wire == 2:
            n, i = _varint(b, i)
            v, i = b[i:i + n], i + n
        elif wire == 5:
            v, i = b[i:i + 4], i + 4
        elif wire == 1:
            v, i = b[i:i + 8], i + 8
        else:
            raise ValueError(f"protobuf wire type {wire}")
        yield key >> 3, v


def _packed(b):
    i, out = 0, []
    while i < len(b):
        v, i = _varint(b, i)
        out.append(v)
    return out


def mvt_water(data):
    """the water polygons of one Mapbox vector tile, as lists of rings in tile units (y down),
    and the tile's extent"""
    polys, extent = [], 4096
    for f, layer in _fields(data):
        if f != 3:
            continue
        name, keys, values, feats = None, [], [], []
        for g, v in _fields(layer):
            if g == 1:
                name = v
            elif g == 2:
                feats.append(v)
            elif g == 3:
                keys.append(v)
            elif g == 4:
                values.append(next((w for h, w in _fields(v) if h == 1), None))   # string values
            elif g == 5:
                extent = v
        if name != b"water":
            continue
        for feat in feats:
            tags, kind, geom = [], 0, []
            for g, v in _fields(feat):
                if g == 2:
                    tags = _packed(v)
                elif g == 3:
                    kind = v
                elif g == 4:
                    geom = _packed(v)
            props = {keys[tags[k]]: values[tags[k + 1]] for k in range(0, len(tags) - 1, 2)}
            if kind == 3 and props.get(b"class") in WATER_CLASSES:
                polys += _polygons(geom)
    return polys, extent


def _polygons(geom):
    """MVT polygon commands -> [[shell, hole, ...], ...]: a ring with positive area in tile units
    (clockwise, y down) starts a polygon, the negative ones after it are its holes"""
    rings, ring, x, y, i = [], [], 0, 0, 0
    while i < len(geom):
        cmd, count = geom[i] & 7, geom[i] >> 3
        i += 1
        if cmd == 7:
            if len(ring) > 2:
                rings.append(ring)
            ring = []
            continue
        for _ in range(count):
            dx, dy = geom[i], geom[i + 1]
            i += 2
            x += (dx >> 1) ^ -(dx & 1)
            y += (dy >> 1) ^ -(dy & 1)
            if cmd == 1:
                ring = [(x, y)]
            else:
                ring.append((x, y))
    out = []
    for r in rings:
        a = sum(x0 * y1 - x1 * y0 for (x0, y0), (x1, y1) in zip(r, r[1:] + r[:1]))
        if a > 0:
            out.append([r])
        elif a < 0 and out:
            out[-1].append(r)
    return out

def num(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def e6(v):
    return int(round(v * 1e6))


def short(name, n):
    """a name that fits n bytes: as it is, else without "Airport" and the like, else cut at a word"""
    for w in ("", " International", " Airport", " Airfield", " Air Base", " Regional"):
        name = name.replace(w, "") if w else name
        if len(name.encode("utf-8")) <= n:
            return name
    for w in ("Aérodrome de ", "Aérodrome d'", "Aéroport de ", "Flugplatz ", "Vliegveld ", "Aeroporto di "):
        if name.startswith(w) and len(name) > len(w):
            name = name[len(w):]
    words = name.split(" ")
    while len(words) > 1 and len(" ".join(words).encode("utf-8")) > n:
        words.pop()
    while len(words) > 1 and words[-1].lower() in ("de", "d'", "of", "the", "la", "le", "du", "van", "-", "/"):
        words.pop()
    return " ".join(words)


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


def airports(src, centres, radius):
    """large and medium airports within radius of any centre, small ones within radius of home or
    SMALL_NM of another centre"""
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
            if kind is None or lat is None:
                continue
            near = [dist_nm(c["lat"], c["lon"], lat, lon) for c in centres]
            if min(near) > radius or (kind == 2 and near[0] > radius and min(near[1:], default=1e9) > SMALL_NM):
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


def find_centres(src, lat0, lon0, spec):
    """[home, then each of spec ('EHAM,EGLL=Heathrow')] as dicts of ident, lat, lon, name"""
    want = [(x.split("=", 1) + [None])[:2] for x in spec.split(",") if x.strip()] if spec else []
    want = [(i.strip().upper(), n.strip() if n else None) for i, n in want]
    found = {}
    with open(src / "airports.csv", newline="", encoding="utf-8") as f:
        for a in csv.DictReader(f):
            for key in (a["icao_code"], a["gps_code"], a["ident"]):
                if key and key.upper() in dict(want) and key.upper() not in found:
                    found[key.upper()] = a
    out = [dict(ident="HOME", lat=lat0, lon=lon0, name="Home")]
    for ident, name in want:
        a = found.get(ident)
        if a is None:
            sys.exit(f"--centres: no airport {ident} in airports.csv")
        if not name:
            name = a["name"]
            for w in (" International", " Airport", " Airfield", " Air Base"):
                name = name.replace(w, "")
        out.append(dict(ident=ident[:4], lat=num(a["latitude_deg"]), lon=num(a["longitude_deg"]), name=name))
    return out


# ---- water ---------------------------------------------------------------------------------
# Prebaked: one picture of the water for each zoom level, made here once so the device only has to
# unpack it into its background when the zoom changes. Each level is the zoom's 360 x 360 px view of
# the centre, drawn at SS times the size and cleaned up the way map makers generalize a delta:
#   specks   water and islands under MIN_AREA_PX px are left out: polder ponds, sandbanks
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
MIN_AREA_PX = 12          # water and islands smaller than this many pixels are left out: specks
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


def tile_zoom(range_nm, lat0):
    """the tile zoom whose 256 px tile is no coarser than the level's pixels"""
    m_px = range_nm * NM / (SIZE / 2)
    return max(0, min(TILE_MAX, math.ceil(math.log2(40075016.686 * math.cos(math.radians(lat0)) / (256 * m_px)))))


def tile_xy(lon, lat, z):
    n = 2 ** z
    return (int((lon + 180) / 360 * n),
            int((1 - math.asinh(math.tan(math.radians(lat))) / math.pi) / 2 * n))


def water_at(tiles, proj, lat0, range_nm, cache):
    """the water around one zoom level, in projected metres, from the tiles of its tile zoom"""
    import numpy as np
    import shapely
    z = tile_zoom(range_nm, lat0)
    half = (SIZE / 2 + 4) * range_nm * NM / (SIZE / 2)
    t = np.linspace(-half, half, 33)            # the square's edge: its corners bulge out in lat/lon
    ex = np.concatenate([t, t, np.full(33, -half), np.full(33, half)])
    ey = np.concatenate([np.full(33, -half), np.full(33, half), t, t])
    lon, lat = proj.inv(ex, ey)
    x0, y1 = tile_xy(lon.min(), lat.min(), z)
    x1, y0 = tile_xy(lon.max(), lat.max(), z)
    parts = []
    for x in range(x0, x1 + 1):
        for y in range(y0, y1 + 1):
            if (z, x, y) not in cache:
                cache[(z, x, y)] = _tile_water(tiles, proj, z, x, y)
            parts.append(cache[(z, x, y)])
    return z, (x1 - x0 + 1) * (y1 - y0 + 1), shapely.union_all(parts)


def _tile_water(tiles, proj, z, x, y):
    import numpy as np
    import shapely
    data = tiles.get(z, x, y)
    if not data:
        return shapely.Polygon()
    polys, extent = mvt_water(data)
    geoms, box = [], shapely.box(0, 0, extent, extent)
    for p in polys:
        try:
            g = shapely.make_valid(shapely.Polygon(p[0], p[1:]))
        except (ValueError, shapely.errors.GEOSException):
            continue
        g = shapely.intersection(g, box)                       # the tile, not its buffer
        if not g.is_empty:
            geoms.append(g)
    if not geoms:
        return shapely.Polygon()
    n = 2 ** z

    def to_m(c):                                # tile units -> lon/lat -> projected metres
        lon = (x + c[:, 0] / extent) / n * 360 - 180
        lat = np.degrees(np.arctan(np.sinh(np.pi * (1 - 2 * (y + c[:, 1] / extent) / n))))
        return np.column_stack(proj.fwd(lon, lat))
    return shapely.transform(shapely.union_all(geoms), to_m)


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
    least = MIN_AREA_PX * (m_px * SS) ** 2
    parts = [shapely.Polygon(g.exterior, [h for h in g.interiors if shapely.Polygon(h).area >= least])
             for g in shapely.get_parts(w) if g.geom_type == "Polygon" and g.area >= least]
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


def water_levels(tiles, centre, previews=None):
    """one centre's zoom levels, coded, in the centre's own projection"""
    proj = Aeqd(centre["lat"], centre["lon"])
    cache, out = {}, []
    print(f"water around {centre['ident']} ({centre['name']})")
    for z in range(ZOOMS):
        tz, n, water = water_at(tiles, proj, centre["lat"], zoom_nm(z), cache)
        idx = bake(water, zoom_nm(z))
        data = rle(idx)
        assert (unrle(data) == idx).all()
        out.append(data)
        if z % 4 == 0 or z == ZOOMS - 1:
            print(f"  zoom {z:2} ({zoom_nm(z):6.1f} NM): tiles z{tz} x{n:<2}  {len(data) / 1024:5.1f} KB")
        if previews:
            d = previews / centre["ident"]
            d.mkdir(parents=True, exist_ok=True)
            preview(idx, d / f"zoom{z:02}.png")
    print(f"  {sum(map(len, out)) / 1024:.0f} KB")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", type=Path, default=ROOT / "tools/.radar_src")
    ap.add_argument("--lat", type=float, default=51.8492)     # Abbenbroek
    ap.add_argument("--lon", type=float, default=4.2436)
    ap.add_argument("--radius", type=float, default=175)
    ap.add_argument("--out", type=Path, default=OUT)
    ap.add_argument("--centres", default=CENTRES, help="airports to centre on besides home: IDENT or IDENT=name, "
                    "comma separated ('' for home alone)")
    ap.add_argument("--preview", type=Path, help="also write each centre's zoom levels as PNGs here")
    a = ap.parse_args()
    fetch(a.src)
    centres = find_centres(a.src, a.lat, a.lon, a.centres)
    apts = airports(a.src, centres, a.radius)
    tiles = Tiles(a.src)
    print(f"water: OpenFreeMap tiles, release {tiles.dir.name}")
    levels = [lv for c in centres for lv in water_levels(tiles, c, a.preview)]
    print(f"  {tiles.fetched} tiles downloaded")
    n_rwy = sum(len(x["rw"]) for x in apts)
    if len(apts) > 65535 or n_rwy > 65535:
        sys.exit("too much for the format: make --radius smaller")
    b = bytearray(struct.pack("<4sHHHHHHiiHHHH", b"RMAP", 3, len(apts), n_rwy, ZOOMS, SIZE, PER_DOUBLE,
                              e6(a.lat), e6(a.lon), int(a.radius), round(ZOOM_MIN_NM * 10), len(centres), 0))
    first = 0
    for x in apts:
        b += struct.pack("<iihHBB4s3sx24sxx", e6(x["lat"]), e6(x["lon"]), x["elev"], first, len(x["rw"]), x["kind"],
                         text(x["ident"], 4), text(x["iata"], 3), text(short(x["name"], 24), 24))
        first += len(x["rw"])
    for x in apts:
        for le, he, elev, length, lid, hid, hard, width in x["rw"]:
            b += struct.pack("<iiiihH4s4sBBH", e6(le[0]), e6(le[1]), e6(he[0]), e6(he[1]), elev, min(65535, length),
                             text(lid, 4), text(hid, 4), int(hard), width, 0)
    for c in centres:
        b += struct.pack("<4sii20s", text(c["ident"], 4), e6(c["lat"]), e6(c["lon"]), text(c["name"], 20))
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
          f"{n_rwy} runways, {len(centres)} centres x {ZOOMS} water levels ({sum(map(len, levels)) / 1024:.0f} KB), "
          f"{len(b) / 1024:.0f} KB")


if __name__ == "__main__":
    main()
