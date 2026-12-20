#!/usr/bin/env python3
"""Tests for extras/faa.py (FAA airport status and TFRs) and extras/approach.py
(go-arounds), with saved FAA files served from a local stand-in: nothing is
fetched from the FAA."""
import json
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "extras"))
import approach  # noqa: E402
import faa  # noqa: E402
import swim  # noqa: E402

aps = swim.load_airports(os.path.join(HERE, "..", "html"))
read = lambda n: open(os.path.join(HERE, "faa", n), "rb").read()
RX = (35.4, -97.6)

# ---- airport status -------------------------------------------------------------------------
f = faa.Faa(aps, lambda: RX, print, None, "test")
d = {(r[0], r[1]): r[2] for r in faa.parse_status(read("status.xml"), f.icao)}
assert d[("KDFW", "S")] == "Ground stop until 5:30 pm CST: thunderstorms", d
assert d[("KOKC", "G")] == "Ground delay program, average 1 hour and 3 minutes, up to 2 hours: low ceilings", d
assert d[("KTUL", "D")] == "Departure delays 16 minutes to 30 minutes, increasing: TM Initiatives:MIT:WX", d
assert d[("PHNL", "N")] == "AD AP CLSD TO V-22 VTOL, until Dec 29 at 18:00 UTC", "Hawaii: P, a closure to some traffic: " + repr(d)
assert d[("KLAW", "C")] == "Closed, until Dec 20 at 06:00 UTC: AD AP CLSD", d
assert len(faa.parse_status(read("status_live.xml"), f.icao)) == 5, "the live sample"

# ---- TFRs: shapes, list and details from a stand-in -----------------------------------------
near = [[-97.7, 35.5], [-97.5, 35.5], [-97.5, 35.3], [-97.7, 35.3], [-97.7, 35.5]]
far = [[-81.65, 24.49], [-81.60, 24.37], [-81.58, 24.38], [-81.65, 24.49]]
shapes = {"type": "FeatureCollection", "features": [
    {"geometry": {"type": "Polygon", "coordinates": [near]}, "properties": {"NOTAM_KEY": "6/4313-1-FDC-F", "TITLE": "Near, OK", "LAST_MODIFICATION_DATETIME": "1"}},
    {"geometry": {"type": "MultiPolygon", "coordinates": [[far], [far]]}, "properties": {"NOTAM_KEY": "6/5945-1-FDC-F", "TITLE": "Key West, FL", "LAST_MODIFICATION_DATETIME": "1"}},
]}
reqs = []


class H(BaseHTTPRequestHandler):
    def do_GET(self):
        reqs.append((self.path, self.headers.get("User-Agent")))
        body = json.dumps(shapes).encode() if "geoserver" in self.path else \
            json.dumps([{"notam_id": "6/4313", "type": "VIP"}, {"notam_id": "6/5945", "type": "SECURITY"}]).encode() if "List" in self.path else \
            read("tfr_detail.xml") if "detail_6_4313" in self.path else b""
        self.send_response(200 if body else 404); self.send_header("Content-Length", str(len(body))); self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


srv = HTTPServer(("127.0.0.1", 0), H)
threading.Thread(target=srv.serve_forever, daemon=True).start()
base = f"http://127.0.0.1:{srv.server_address[1]}"
faa.TFR_SHAPES, faa.TFR_LIST, faa.TFR_DETAIL = base + "/geoserver", base + "/tfrList", base + "/download/detail_{}.xml"
faa.time.sleep = lambda s: None
f.update_tfrs()
rows = f.snapshot()["tfrs"]
assert [r[0] for r in rows] == ["6/4313", "6/5945", "6/5945"], "one row per shape: " + repr([r[0] for r in rows])
r = rows[0]
assert r[1] == "VIP" and r[2] == "Near, OK", r[:3]
assert r[3] == faa.utc("2026-12-22T01:45:00") and r[4] == faa.utc("2026-12-22T15:00:00"), r[3:5]
assert r[5:8] == [0, 4999, 1], "surface to 4,999 ft above the ground: " + repr(r[5:8])
assert r[8].startswith("AIRSPACE BELGRADE, MT") and r[9][:2] == [35.5, -97.7], (r[8][:40], r[9][:2])
assert rows[1][1] == "SECURITY" and rows[1][5:8] == [0, 0, 0], "far away: no details fetched"
assert sum("detail" in p for p, _ in reqs) == 1 and all(ua == "test" for _, ua in reqs), reqs
f.update_tfrs()
assert sum("detail" in p for p, _ in reqs) == 1, "details only again when the TFR changes"

# ---- go-arounds ------------------------------------------------------------------------------
rws = approach.load_runways(os.path.join(HERE, "..", "html"), RX)
okc = [r for r in rws if r[0] == "KOKC" and r[1] == "17R"]
assert okc, "KOKC 17R from aero.bin"
ap, rwy, tlat, tlon, ux, uy, elev = okc[0]
seen = []
g = approach.GoArounds(rws, lambda *a: seen.append(a))


def at(nm_before, alt, rate, t, hexid="a12345", ground=False):
    import math
    cl = math.cos(math.radians(tlat))
    lat, lon = tlat - uy * nm_before / 60, tlon - ux * nm_before / 60 / cl
    trk = math.degrees(math.atan2(ux, uy)) % 360
    g.update({"hex": hexid, "flight": "SWA1  ", "lat": lat, "lon": lon, "alt_baro": "ground" if ground else alt,
              "track": trk, "baro_rate": rate, "seen_pos": 0.5}, t)


# down final to 300 ft, then climbing away without touching down
for k, (d_, h) in enumerate([(5, 1500), (4, 1250), (3, 950), (2, 650), (1, 350), (0.5, 300)]):
    at(d_, elev + h, -700, 1000 + k * 30)
assert not seen
at(-0.5, elev + 900, 1500, 1200)
assert seen == [("a12345", "SWA1", "KOKC", "17R", 1200)], seen
# one that lands is not
for k, (d_, h) in enumerate([(4, 1250), (2, 650), (0.5, 150)]):
    at(d_, elev + h, -700, 2000 + k * 30, "b22222")
at(-0.5, 0, 0, 2100, "b22222", ground=True)
at(-1.5, elev + 800, 1500, 2160, "b22222")
assert len(seen) == 1, seen

# ---- the nearest long runways (emergency alerts) ---------------------------------------------
L = approach.long_runways(os.path.join(HERE, "..", "html"))
near = approach.nearest(L, 36.17, -97.08, 5000)
assert [n[0] for n in near] == ["KSWO", "KF22", "KCUH"] and near[0][3] == 7401, near
assert 200 < near[0][2] < 220 and near[0][1] < 1, "bearing and distance: " + repr(near[0])
assert all(n[3] >= 3000 for n in approach.nearest(L, 36.17, -97.08, 3000, 10))
# TFMS programs (swim.py) join the status, where the status page has none for that airport and kind
f.delays = [["KOKC", "S", "Ground stop (status page)"]]
f.extra = lambda: [["KOKC", "S", "Ground stop [TFMS]"], ["KSEA", "G", "Ground delay program [TFMS]"]]
assert f.snapshot()["delays"] == [["KOKC", "S", "Ground stop (status page)"], ["KSEA", "G", "Ground delay program [TFMS]"]], f.snapshot()
f.extra = None
print(f"faa tests passed ({len(rows)} TFR shapes, {len(d)} delays, {len(rws)} runway ends)")
