#!/usr/bin/env python3
"""Serves the web preview on http://127.0.0.1:8000/ with real ADS-B traffic for its radar.

The public ADS-B feeds the knob reads (adsb.lol, adsb.fi) send no CORS headers, so a page can't
read them itself; this relays them from the same origin as the page: GET /feed?lat=..&lon=..&r=..
(r in NM, at most 250) answers with the first feed that works, its name in X-Feed.

    ./serve.py                 # preview/web after ./build.sh (knob.wasm, radar_map.bin)
    ./serve.py --dir DIR       # a folder with knob-preview.html (the one-file page) in it
    ./serve.py --port 8080
    AIRPLANES_LIVE_KEY=... ./serve.py   # airplanes.live too, last (it asks for a key now)

Only numbers from the request go into the feed URLs, and it listens on 127.0.0.1 unless --bind says
otherwise.
"""
import argparse
import functools
import http.server
import os
import sys
import urllib.error
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
FEEDS = [
    ("adsb.lol", "https://api.adsb.lol/v2/point/{lat:.4f}/{lon:.4f}/{r}"),
    ("adsb.fi", "https://opendata.adsb.fi/api/v2/lat/{lat:.4f}/lon/{lon:.4f}/dist/{r}"),
    ("airplanes.live", "https://api.airplanes.live/v2/point/{lat:.4f}/{lon:.4f}/{r}"),
]
KEY = os.environ.get("AIRPLANES_LIVE_KEY", "")


def fetch(lat, lon, r):
    """(name, body) from the first feed that answers, else (None, why)"""
    why = []
    for name, fmt in FEEDS:
        if name == "airplanes.live" and not KEY:
            continue
        req = urllib.request.Request(fmt.format(lat=lat, lon=lon, r=r), headers={"User-Agent": "knob-radar-preview/1.0"})
        if name == "airplanes.live":
            req.add_header("X-API-Key", KEY)
        try:
            with urllib.request.urlopen(req, timeout=8) as res:
                return name, res.read()
        except urllib.error.HTTPError as e:
            why.append(f"{name}: HTTP {e.code}")
        except Exception as e:  # timeouts, DNS, TLS
            why.append(f"{name}: {type(e).__name__}")
    return None, ", ".join(why) or "no feed"


class Handler(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        url = urllib.parse.urlparse(self.path)
        if url.path != "/feed":
            return super().do_GET()
        q = urllib.parse.parse_qs(url.query)
        try:
            lat = max(-90.0, min(90.0, float(q["lat"][0])))
            lon = max(-180.0, min(180.0, float(q["lon"][0])))
            r = max(1, min(250, int(float(q["r"][0]))))
        except (KeyError, ValueError, IndexError):
            self.send_error(400, "feed?lat=..&lon=..&r=..")
            return
        name, body = fetch(lat, lon, r)
        if not name:
            self.send_response(502)
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.end_headers()
            self.wfile.write(body.encode())
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Feed", name)
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        if "/feed" not in (args[0] if args else ""):
            super().log_message(fmt, *args)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", type=int, default=8000)
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--dir", default=os.path.join(HERE, "web"), help="what to serve (default: preview/web)")
    a = ap.parse_args()
    page = next((f for f in ("index.html", "knob-preview.html") if os.path.exists(os.path.join(a.dir, f))), None)
    if not page:
        sys.exit(f"nothing to serve in {a.dir}: run ./build.sh first, or --dir where knob-preview.html is")
    srv = http.server.ThreadingHTTPServer((a.bind, a.port), functools.partial(Handler, directory=a.dir))
    path = "" if page == "index.html" else page
    print(f"web preview on http://{a.bind}:{a.port}/{path}  (radar traffic: /feed, from {', '.join(n for n, _ in FEEDS if n != 'airplanes.live' or KEY)})")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
