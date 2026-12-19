#!/usr/bin/env python3
"""Caching proxy for OpenStreetMap vector tiles used by the WebAssembly plotter,
and the terrain shading tiles it draws hills with.

The plotter asks this server (through lighttpd) for <instance>/osm/{z}/{x}/{y}.pbf.
Tiles come from OpenFreeMap's planet build (OpenMapTiles schema, zoom 0-14),
are stored gzip-compressed under the cache directory, and are served from disk
afterwards, so each tile is downloaded from OpenFreeMap at most once a month.

<instance>/osm/relief/{z}/{x}/{y}.bin (zoom 3-12) is hill shading: the
Terrarium elevation tile (Mapzen terrain tiles, AWS open data) for the same
place is decoded and shaded here (light from the north-west), and the plotter
gets 256 x 256 bytes, 180 for flat ground. These are kept for a year.

Only the Python standard library is used. Settings come from the environment:
  OSM_CACHE_DIR     cache directory (default /var/cache/tar1090-osm)
  OSM_CACHE_MAX_GB  size limit; the oldest tiles are removed past it (default 20)
  OSM_LISTEN        host:port to listen on (default 127.0.0.1:30980)
  OSM_TILEJSON      TileJSON naming the current tile URL template
                    (default https://tiles.openfreemap.org/planet)
  RELIEF_URL        elevation tile URL template, Terrarium PNG encoding
                    (default https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png)
"""

import gzip
import json
import math
import os
import re
import struct
import zlib
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

CACHE_DIR = os.environ.get("OSM_CACHE_DIR", "/var/cache/tar1090-osm")
MAX_BYTES = int(float(os.environ.get("OSM_CACHE_MAX_GB", "20")) * 1e9)
HOST, PORT = os.environ.get("OSM_LISTEN", "127.0.0.1:30980").rsplit(":", 1)
TILEJSON = os.environ.get("OSM_TILEJSON", "https://tiles.openfreemap.org/planet")
MAX_ZOOM = 14
FRESH_S = 30 * 86400          # refetch tiles older than this
TEMPLATE_TTL_S = 6 * 3600     # re-read the TileJSON this often
USER_AGENT = "tar1090x-tile-cache/1.0"

PATH_RE = re.compile(r"/osm/(\d{1,2})/(\d{1,5})/(\d{1,5})\.pbf$")
RELIEF_RE = re.compile(r"/osm/relief/(\d{1,2})/(\d{1,5})/(\d{1,5})\.bin$")
RELIEF_URL = os.environ.get("RELIEF_URL", "https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png")
RELIEF_MINZ, RELIEF_MAXZ = 3, 12
RELIEF_FRESH_S = 365 * 86400

upstream_slots = threading.BoundedSemaphore(8)
key_locks = {}
key_locks_guard = threading.Lock()
template = {"url": None, "at": 0.0}
template_guard = threading.Lock()


def log(*args):
    print(*args, flush=True)


def tile_template():
    """URL template of the current planet build, from the TileJSON."""
    with template_guard:
        if template["url"] and time.time() - template["at"] < TEMPLATE_TTL_S:
            return template["url"]
        try:
            req = urllib.request.Request(TILEJSON, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(req, timeout=15) as r:
                url = json.load(r)["tiles"][0]
            if url != template["url"]:
                log("tile template:", url)
            template["url"], template["at"] = url, time.time()
        except Exception as e:  # keep the last good template
            log("TileJSON failed:", e)
            if not template["url"]:
                raise
            template["at"] = time.time() - TEMPLATE_TTL_S + 300
        return template["url"]


def fetch_upstream(z, x, y):
    """Return gzip bytes of the tile, b"" for an empty tile."""
    url = tile_template().replace("{z}", str(z)).replace("{x}", str(x)).replace("{y}", str(y))
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT, "Accept-Encoding": "gzip"})
    with upstream_slots:
        try:
            with urllib.request.urlopen(req, timeout=20) as r:
                body = r.read()
                enc = r.headers.get("Content-Encoding", "")
        except urllib.error.HTTPError as e:
            if e.code in (204, 404):
                return b""
            raise
    if not body:
        return b""
    return body if enc == "gzip" or body[:2] == b"\x1f\x8b" else gzip.compress(body, 6)


def lock_for(key):
    with key_locks_guard:
        lk = key_locks.get(key)
        if lk is None:
            lk = key_locks[key] = threading.Lock()
        return lk


def get_tile(z, x, y):
    path = os.path.join(CACHE_DIR, str(z), str(x), f"{y}.pbf")
    key = (z, x, y)
    with lock_for(key):
        try:
            st = os.stat(path)
            if time.time() - st.st_mtime < FRESH_S:
                with open(path, "rb") as f:
                    return f.read()
        except FileNotFoundError:
            st = None
        try:
            data = fetch_upstream(z, x, y)
        except Exception as e:
            if st is not None:  # serve the stale copy
                with open(path, "rb") as f:
                    return f.read()
            raise RuntimeError(f"upstream {z}/{x}/{y}: {e}")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = f"{path}.{threading.get_ident()}.tmp"
        with open(tmp, "wb") as f:
            f.write(data)
        os.replace(tmp, path)
    with key_locks_guard:
        key_locks.pop(key, None)
    return data


def png_rgb(data):
    """Decode an 8-bit RGB or RGBA PNG (no interlace) into (width, height, rows of RGB bytes)."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    o, idat, w = 8, [], 0
    while o + 8 <= len(data):
        n, kind = struct.unpack(">I4s", data[o:o + 8])
        body = data[o + 8:o + 8 + n]
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or ctype not in (2, 6) or interlace:
                raise ValueError("unsupported PNG")
            bpp = 3 if ctype == 2 else 4
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"IEND":
            break
        o += 12 + n
    raw = zlib.decompress(b"".join(idat))
    stride = w * bpp
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if f == 1:
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 255
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif f == 3:
            for i in range(stride):
                line[i] = (line[i] + ((line[i - bpp] if i >= bpp else 0) + prev[i]) // 2) & 255
        elif f == 4:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line if bpp == 3 else bytearray(v for i, v in enumerate(line) if i % 4 != 3))
        prev = line
    return w, h, rows


def hillshade(z, y, png):
    """256 x 256 shade bytes for a Terrarium tile: 180 is flat, lower faces away from the light."""
    w, h, rows = png_rgb(png)
    elev = [[r[3 * i] * 256 + r[3 * i + 1] + r[3 * i + 2] / 256 - 32768 for i in range(w)] for r in rows]
    lat = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * (y + 0.5) / (1 << z)))))
    px = 40075016.686 * math.cos(math.radians(lat)) / (w << z)    # metres per pixel
    exag = 1 + max(0, 9 - z) * 0.6                                  # hills read better zoomed out
    az, alt = math.radians(315), math.radians(45)
    sa, ca = math.sin(alt), math.cos(alt)
    out = bytearray(w * h)
    for j in range(h):
        up, row, dn = elev[max(j - 1, 0)], elev[j], elev[min(j + 1, h - 1)]
        for i in range(w):
            l, r = max(i - 1, 0), min(i + 1, w - 1)
            dzdx = (row[r] - row[l]) / ((r - l) * px) * exag
            dzdy = (dn[i] - up[i]) / ((min(j + 1, h - 1) - max(j - 1, 0)) * px) * exag
            slope = math.atan(math.hypot(dzdx, dzdy))
            aspect = math.atan2(dzdy, -dzdx)
            v = sa * math.cos(slope) + ca * math.sin(slope) * math.cos(az - math.pi / 2 - aspect)
            out[j * w + i] = max(0, min(255, int(v / sa * 180 + 0.5)))
    return bytes(out)


def get_relief(z, x, y):
    path = os.path.join(CACHE_DIR, "relief", str(z), str(x), f"{y}.bin")
    with lock_for(("relief", z, x, y)):
        try:
            if time.time() - os.stat(path).st_mtime < RELIEF_FRESH_S:
                with open(path, "rb") as f:
                    return f.read()
        except FileNotFoundError:
            pass
        url = RELIEF_URL.replace("{z}", str(z)).replace("{x}", str(x)).replace("{y}", str(y))
        req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
        with upstream_slots:
            with urllib.request.urlopen(req, timeout=20) as r:
                png = r.read()
        data = gzip.compress(hillshade(z, y, png), 6)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = f"{path}.{threading.get_ident()}.tmp"
        with open(tmp, "wb") as f:
            f.write(data)
        os.replace(tmp, path)
    with key_locks_guard:
        key_locks.pop(("relief", z, x, y), None)
    return data


def prune_loop():
    """Every hour, delete the oldest tiles while the cache is over its limit."""
    while True:
        try:
            files, total = [], 0
            for root, _, names in os.walk(CACHE_DIR):
                for n in names:
                    p = os.path.join(root, n)
                    try:
                        st = os.stat(p)
                    except FileNotFoundError:
                        continue
                    files.append((st.st_mtime, st.st_size, p))
                    total += st.st_size
            if total > MAX_BYTES:
                files.sort()
                for _, size, p in files:
                    if total <= MAX_BYTES * 0.9:
                        break
                    try:
                        os.remove(p)
                        total -= size
                    except OSError:
                        pass
                log(f"pruned cache to {total / 1e9:.1f} GB")
        except Exception as e:
            log("prune failed:", e)
        time.sleep(3600)


class Handler(BaseHTTPRequestHandler):
    server_version = "tar1090x-tile-cache"
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        r = RELIEF_RE.search(self.path.split("?", 1)[0])
        if r:
            z, x, y = (int(v) for v in r.groups())
            if not RELIEF_MINZ <= z <= RELIEF_MAXZ or x >= 1 << z or y >= 1 << z:
                return self.reply(404, b"no such tile\n", "text/plain")
            try:
                data = get_relief(z, x, y)
            except Exception as e:
                log("relief", z, x, y, e)
                return self.reply(502, b"tile unavailable\n", "text/plain", cache="no-store")
            return self.reply(200, data, "application/octet-stream", gz=True, cache="public, max-age=2592000")
        m = PATH_RE.search(self.path.split("?", 1)[0])
        if not m:
            return self.reply(404, b"not found\n", "text/plain")
        z, x, y = (int(v) for v in m.groups())
        if z > MAX_ZOOM or x >= 1 << z or y >= 1 << z:
            return self.reply(404, b"no such tile\n", "text/plain")
        try:
            data = get_tile(z, x, y)
        except Exception as e:
            log(e)
            return self.reply(502, b"tile unavailable\n", "text/plain", cache="no-store")
        self.reply(200, data, "application/x-protobuf", gz=bool(data))

    def reply(self, code, body, ctype, gz=False, cache="public, max-age=604800"):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        if gz:
            self.send_header("Content-Encoding", "gzip")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", cache)
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):  # quiet: lighttpd logs requests
        pass


def main():
    os.makedirs(CACHE_DIR, exist_ok=True)
    threading.Thread(target=prune_loop, daemon=True).start()
    srv = ThreadingHTTPServer((HOST, int(PORT)), Handler)
    srv.daemon_threads = True
    log(f"serving OSM tiles on {HOST}:{PORT}, cache {CACHE_DIR}, limit {MAX_BYTES / 1e9:.0f} GB")
    srv.serve_forever()


if __name__ == "__main__":
    main()
