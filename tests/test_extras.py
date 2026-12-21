#!/usr/bin/env python3
"""Tests for extras/wasm1090-extras.py with made-up readsb files, a small
aircraft database and a local stand-in for an aggregator's API."""
import gzip
import importlib.util
import json
import os
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
tmp = tempfile.mkdtemp(prefix="extras-test-")
html = os.path.join(tmp, "html"); db = os.path.join(html, "db-test"); os.makedirs(db)
out = os.path.join(tmp, "out"); state = os.path.join(tmp, "state")


def gz(name, obj):
    with open(os.path.join(db, name + ".js"), "wb") as f:
        f.write(gzip.compress(json.dumps(obj).encode()))


gz("A", {"children": ["AE"], "00001": ["N1", "C172", "00", "CESSNA 172"]})
gz("AE", {"1234": ["05-1234", "C17", "10", "BOEING C-17"], "5678": ["N5678", "R44", "01", "ROBINSON R44"]})
gz("icao_aircraft_types2", {"C172": ["CESSNA 172", "L1P", "L"], "C17": ["BOEING C-17", "L4J", "H"], "R44": ["R44", "H1P", "L"]})

RX = (35.0, -97.0)
aircraft = [
    {"hex": "a00001", "flight": "N1      ", "lat": 35.0, "lon": -96.5, "alt_baro": 3000, "gs": 100, "seen_pos": 0.5, "squawk": "1200"},
    {"hex": "ae1234", "flight": "RCH123  ", "lat": 36.0, "lon": -97.0, "alt_baro": 30000, "gs": 450, "seen_pos": 0.5, "squawk": "7700"},
    {"hex": "ae5678", "flight": "", "lat": 34.9, "lon": -97.1, "alt_baro": "ground", "gs": 0, "seen_pos": 0.5},
    {"hex": "a11111", "flight": "SWA1234 ", "lat": 34.0, "lon": -98.0, "alt_baro": 51000, "gs": 660, "seen_pos": 1.0},
]
with open(os.path.join(tmp, "aircraft.json"), "w") as f:
    json.dump({"now": time.time(), "aircraft": aircraft}, f)
with open(os.path.join(tmp, "receiver.json"), "w") as f:
    json.dump({"lat": RX[0], "lon": RX[1]}, f)

sent = []
agg_reqs = []


class Agg(BaseHTTPRequestHandler):
    def do_GET(self):
        agg_reqs.append(self.path)
        body = json.dumps({"ac": [
            {"hex": "a00001", "lat": 35.0, "lon": -96.5, "alt_baro": 3000},
            {"hex": "a22222", "flight": "UAL9 ", "lat": 35.5, "lon": -97.5, "alt_baro": 12000, "track": 90, "gs": 300},
            {"hex": "a33333", "lat": 50.0, "lon": -97.0, "alt_baro": 12000},   # outside the radius
        ]}).encode()
        self.send_response(200); self.send_header("Content-Type", "application/json"); self.send_header("Content-Length", str(len(body))); self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        sent.append((self.path, self.headers.get("Title"), self.rfile.read(n).decode()))
        self.send_response(200); self.send_header("Content-Length", "0"); self.end_headers()

    def log_message(self, *a):
        pass


srv = HTTPServer(("127.0.0.1", 0), Agg)
threading.Thread(target=srv.serve_forever, daemon=True).start()
port = srv.server_address[1]
os.environ.update({
    "EXTRAS_AIRCRAFT": os.path.join(tmp, "aircraft.json"), "EXTRAS_RECEIVER": os.path.join(tmp, "receiver.json"),
    "EXTRAS_OUT": out, "EXTRAS_STATE": state, "EXTRAS_HTML": html,
    "ALERT_NTFY": f"http://127.0.0.1:{port}/topic", "ALERT_WATCH": "N1", "ALERT_LINK": "https://example.test/wasm1090/",
    "COMPARE_URL": f"http://127.0.0.1:{port}/v2/lat/{{lat}}/lon/{{lon}}/dist/{{nm}}", "COMPARE_NAME": "TestAgg", "COMPARE_RADIUS_NM": "250",
    "FAA_STATUS": "0", "FAA_TFR": "0",   # tests/test_faa.py covers these; nothing goes to the FAA from here
})
spec = importlib.util.spec_from_file_location("extras", os.path.join(HERE, "..", "extras", "wasm1090-extras.py"))
ex = importlib.util.module_from_spec(spec); spec.loader.exec_module(ex)

x = ex.Extras()
x.run(once=True)
x.compare()
time.sleep(1.5)   # alerts go out on threads

rng = json.load(open(os.path.join(out, "range.json")))
assert len(rng["bands"]) == 3 and all(len(b["points"]) == 180 for b in rng["bands"]), rng
low = [p for p in rng["bands"][0]["points"] if p]
high = [p for p in rng["bands"][2]["points"] if p]
assert len(low) == 2 and [35.0, -96.5] in low, low                # N1 east at 3,000 ft, the helicopter on the ground
assert len(high) == 2, high                                       # RCH123 north, SWA1234 south-west
seen = json.load(open(os.path.join(out, "seen.json")))
assert seen["aircraft"] == 4, seen
assert ["C172", 1] in seen["types"] and ["C17", 1] in seen["types"], seen["types"]
assert seen["operators"] == [["RCH", 1], ["SWA", 1]], seen["operators"]
why = {e["hex"]: set() for e in seen["interesting"]}
for e in seen["interesting"]:
    why[e["hex"]] |= set(e["why"])
assert why.get("ae1234") == {"military"}, why
assert why.get("ae5678") == {"interesting", "helicopter"}, why
assert why.get("a11111") == {"high", "fast"}, why
assert all(e["live"] for e in seen["interesting"] if e["hex"] != "ae5678"), seen["interesting"]
cmp = json.load(open(os.path.join(out, "compare.json")))
assert agg_reqs and "/lat/35.0000/lon/-97.0000/dist/250" in agg_reqs[0], agg_reqs
assert cmp["source"] == "TestAgg" and cmp["aggregator"] == 2 and cmp["here"] == 1 and cmp["only_here"] == 3, cmp
assert [m[0] for m in cmp["missing"]] == ["a22222"] and cmp["missing"][0][1] == "UAL9", cmp["missing"]
titles = sorted(t for _, t, _ in sent)
assert titles == ["wasm1090: N1", "wasm1090: N5678 interesting", "wasm1090: RCH123", "wasm1090: RCH123 military"], sent
body = [b for _, t, b in sent if t == "wasm1090: RCH123"][0]
assert "squawking 7700 (emergency)" in body and "C17" in body and "30,000 ft" in body, body
# no repeat inside the cooldown
x.last_mtime = 0
x.run(once=True)
time.sleep(1)
assert len(sent) == 4, sent
mil = [b for _, t, b in sent if t == "wasm1090: RCH123 military"][0]
assert mil.startswith("RCH123 (military) in range, C17 05-1234, 30,000 ft, 60 nm"), mil
# a type never seen here before (after the first two days), and a type on ALERT_TYPES
x.known_since = "2020-01-01"
ex.ALERT_TYPES[:] = ["R44"]
gz("A", {"children": ["AE"], "00001": ["N1", "C172", "00", "CESSNA 172"], "00002": ["N2", "B52", "10", "BOEING B-52"],
         "00003": ["N3", "R44", "00", "ROBINSON R44"]})
x.db.files.clear(); x.db.cache.clear()
x.update({"now": time.time(), "aircraft": [{"hex": "a00002", "flight": "DOOM1", "lat": 35.1, "lon": -97.0, "alt_baro": 31000, "seen_pos": 0.5},
                                           {"hex": "a00003", "flight": "N3", "lat": 35.1, "lon": -97.0, "alt_baro": 1000, "seen_pos": 0.5}]})
time.sleep(1)
new = {t: b for _, t, b in sent[4:]}
assert "B52" in x.types_ever and any(e["hex"] == "a00002" and "new type" in e["why"] for e in x.interesting), x.interesting[-2:]
assert "(military, new type)" in new.get("wasm1090: DOOM1 military", ""), new
assert any("on the type list" in b for b in new.values()), new
del sent[4:]
ex.ALERT_TYPES[:] = []
# loitering: circling 5 nm round one point at 2,500 ft for 30 minutes; not over an airport
x.loiter_aps = []
import math
t0 = time.time()


def circle(h, alt):
    return [x.loiter_sample(h, t0 + 60 * i, 35.5 + 5 / 60 * math.sin(i / 3), -97.5 + 5 / 60 / 0.81 * math.cos(i / 3), alt(i)) for i in range(40)]


hits = circle("a0000f", lambda i: 2500 + 100 * (i % 3))
assert hits.index(True) == 30 and hits.count(True) == 1, hits
x.loiter_aps = [(35.5, -97.5)]
assert not any(circle("a0000e", lambda i: 2500)), "over an airport"
x.loiter_aps = []
assert not any(circle("a0000d", lambda i: 2500 + 3000 * (i % 2))), "training: altitude all over"
assert not any(x.loiter_sample("a0000c", t0 + 60 * i, 35.5 + 0.03 * i, -97.5, 2500) for i in range(40)), "passing through"
# an FAA SWIM diversion: listed under Seen today and alerted; the hex comes from the live callsign
x.by_flight["RCH123"] = "ae1234"   # RCH123 live again
x.diverted({"cs": "RCH123", "hex": "", "type": "", "from": "KTIK"}, "KDOV", "KOKC")
time.sleep(1)
assert sent[-1][1] == "wasm1090: RCH123 diverting" and "diverting to KOKC (was KDOV), from KTIK" in sent[-1][2], sent[-1]
assert any(e["why"] == ["diverting"] and e["hex"] == "ae1234" for e in x.interesting), x.interesting[-1]
sent.pop()
# a go-around (approach.py finds them): Seen today and an alert
x.went_around("a00001", "N1", "KOKC", "17R", time.time())
assert ex.light({"category": "A1"}, {}) and ex.light({}, {"desc": "L1P"}) and not ex.light({"category": "A3"}, {"desc": "L1P"})
assert not ex.light({}, {"desc": "L2J"})
time.sleep(1)
assert sent[-1][1] == "wasm1090: N1 go-around" and "N1 went around at KOKC runway 17R, C172" in sent[-1][2], sent[-1]
assert any(e["why"] == ["go-around"] and e["hex"] == "a00001" for e in x.interesting)
sent.pop()
# flight history: one flight per aircraft so far, in its shard for the page
hist = json.load(open(os.path.join(out, "history", "ae.json")))
assert set(hist["aircraft"]) == {"ae1234", "ae5678"} and hist["aircraft"]["ae1234"][0][2] == "RCH123", hist
# a gap of more than 20 minutes starts another flight
t0 = x.hist_today["a00001"][0][1]
x.hist_note("a00001", "N1", t0 + 1500)
x.hist_note("a00001", "N1", t0 + 1600)
assert [s_[0] for s_ in x.hist_today["a00001"]] == [x.hist_today["a00001"][0][0], round(t0 + 1500)], x.hist_today["a00001"]
x.write_history()
assert len(json.load(open(os.path.join(out, "history", "a0.json")))["aircraft"]["a00001"]) == 2
# an emergency alert names the nearest airports it could use and its FAA flight plan
x.long_rwys = [("KOKC", 35.393, -97.601, 9802), ("KTIK", 35.415, -97.387, 11600), ("KPWA", 35.534, -97.647, 7199), ("KXYZ", 36.0, -97.0, 2500)]
class FakeSwim:
    flights = {"RCH123": {"from": "KDOV", "to": "KTIK"}}
x.swim = FakeSwim()
h = x.emergency_help({"lat": 36.0, "lon": -97.0, "category": "A5"}, "RCH123")
assert h.startswith(". Nearest: KTIK ") and "(11,600 ft)" in h and "KXYZ" not in h, h
assert h.endswith(". Filed with the FAA: KDOV - KTIK"), h
# the filed route and fixes ahead, by hex, for the page; written again only when they change
class RouteSwim:
    def routes(self):
        return {"ae1234": ["RCH123", "KDOV..J6..KTIK", [["SBY", 1700000000]]]}
x.swim = RouteSwim()
x.write_routes()
rt = json.load(open(os.path.join(out, "routes", "ae.json")))
assert rt == {"aircraft": {"ae1234": ["RCH123", "KDOV..J6..KTIK", [["SBY", 1700000000]]]}}, rt
m = os.path.getmtime(os.path.join(out, "routes", "ae.json")); time.sleep(0.05); x.write_routes()
assert os.path.getmtime(os.path.join(out, "routes", "ae.json")) == m, "unchanged: not written again"
class FakeNasr:   # the route placed on the map (nasr.py), once per route text
    points = {"SBY": 1}
    calls = 0
    def resolve(self, text):
        FakeNasr.calls += 1
        return [["KDOV", 39.13, -75.47], ["KTIK", 35.41, -97.39]]
x.nasr = FakeNasr()
x.write_routes(); x.write_routes()
rt = json.load(open(os.path.join(out, "routes", "ae.json")))
assert rt["aircraft"]["ae1234"][3] == [["KDOV", 39.13, -75.47], ["KTIK", 35.41, -97.39]], rt
assert FakeNasr.calls == 1, "placed once, then kept"
# how far each aircraft is from its filed route's line: KOKC - a dogleg through BAMBI - KTUL
x.route_hex = {"a1": [["KOKC", 35.39, -97.60], ["BAMBI", 34.20, -96.60], ["KTUL", 36.20, -95.89]],
               "a2": [["KOKC", 35.39, -97.60], ["BAMBI", 34.20, -96.60], ["KTUL", 36.20, -95.89]],
               "a3": [["KOKC", 35.39, -97.60], ["KTUL", 36.20, -95.89]]}
x.positions = {"a1": (34.25, -96.62, False),   # on the dogleg: far from the great circle, but on its route
               "a2": (34.20, -95.60, False),   # 49 nm east of BAMBI
               "a3": (35.42, -97.55, False)}   # near KOKC: not judged
off = x.route_offsets()
assert off["a1"] <= 4 and 45 < off["a2"] < 55 and off["a3"] == 0, off
x.route_hex, x.positions = {}, {}
x.nasr = None
x.swim = None
# state survives a restart
x.save_state()
y = ex.Extras()
assert len(y.day_hex) == 6 and "ae1234" in y.known and y.range_days and "B52" in y.types_ever, "state reloaded"
assert len(y.hist_today["a00001"]) == 2, "history reloaded"
# the next day: today's flights become the past, and are still in the page's file
y.day = "2000-01-01"
y.roll_day()
assert not y.hist_today and len(y.hist_past.get("a00001", [])) == 2, (y.hist_today, y.hist_past.get("a00001"))
y.write_history()
assert len(json.load(open(os.path.join(out, "history", "a0.json")))["aircraft"]["a00001"]) == 2
print(f"wasm1090-extras tests passed ({len(seen['interesting'])} interesting, {len(sent)} alerts)")
