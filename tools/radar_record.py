#!/usr/bin/env python3
"""Records adsb.lol answers the way the knob asks for them, for tests/host/radar_motion.c.

    python3 tools/radar_record.py OUT_DIR [--lat 51.8492 --lon 4.2436 --r 30 --minutes 15]

One ask every 10 s (the knob's pace), backing off to 10 min on a refusal (honouring Retry-After),
as radar_net.c does. Each answer goes to OUT_DIR/NNNN.json; OUT_DIR/index.tsv has, per answer, the
local times (ms, one clock) it was asked, its first byte came and its last byte came.
"""
import argparse, os, socket, sys, time, urllib.error, urllib.request

FEED = "https://api.adsb.lol/v2/point/{lat:.4f}/{lon:.4f}/{r}"
POLL_S, BACKOFF_S, BACKOFF_MAX_S = 10, 30, 600


def ms():
    return int(time.monotonic() * 1000)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--lat", type=float, default=51.8492)
    ap.add_argument("--lon", type=float, default=4.2436)
    ap.add_argument("--r", type=int, default=30)
    ap.add_argument("--minutes", type=float, default=15)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    idx = open(os.path.join(a.out, "index.tsv"), "a")
    end, n, backoff = time.monotonic() + a.minutes * 60, 0, 0
    url = FEED.format(lat=a.lat, lon=a.lon, r=a.r)
    while time.monotonic() < end:
        t0 = time.monotonic()
        sent = ms()
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "knob-radar-recorder/1.0"})
            with urllib.request.urlopen(req, timeout=15) as resp:
                first = resp.read(1)
                t_first = ms()
                body = first + resp.read()
                t_last = ms()
            name = f"{n:04d}.json"
            with open(os.path.join(a.out, name), "wb") as f:
                f.write(body)
            idx.write(f"{name}\t{sent}\t{t_first}\t{t_last}\n")
            idx.flush()
            n += 1
            backoff = 0
            print(f"{name} {len(body)} B, first byte {t_first - sent} ms, all {t_last - sent} ms", flush=True)
        except urllib.error.HTTPError as e:
            after = int(e.headers.get("Retry-After") or 0)
            backoff = min(max(after, backoff * 2 or BACKOFF_S), BACKOFF_MAX_S)
            print(f"HTTP {e.code}: waiting {backoff} s", flush=True)
        except (urllib.error.URLError, socket.timeout, OSError) as e:
            backoff = min(backoff * 2 or BACKOFF_S, BACKOFF_MAX_S)
            print(f"{type(e).__name__}: waiting {backoff} s", flush=True)
        time.sleep(max(0, (backoff or POLL_S) - (time.monotonic() - t0)))
    print(f"{n} answers in {a.out}")


if __name__ == "__main__":
    sys.exit(main())
