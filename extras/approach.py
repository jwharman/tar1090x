"""Go-arounds and missed approaches near the receiver, for tar1090x-extras.

An aircraft counts as on final when it is lined up with a runway (track within
20 degrees of the runway's, within 0.8 nm of the extended centreline), 0.3 to
6 nm before the threshold and under 1,500 ft above the airport. If it then
climbs 500 ft or more above the lowest it got on that final, without touching
down, within 5 minutes, and was below 1,000 ft above the airport at the
lowest, it went around. The page (wasm/plotter/airports.h) uses the same
rules for the Airports board.

Runways and airports come from the plotter's aero.bin (wasm/pack-aero.js).
"""

import glob
import math
import os
import struct

NEAR_NM = 330


def read_aero(html):
    """(runways, airports) from aero.bin: runways as (lat1, lon1, lat2, lon2, length ft,
    end 1, end 2, airport index), airports as (ident, lat, lon, elevation ft)"""
    files = sorted(glob.glob(os.path.join(html, "aero_*.bin")) + glob.glob(os.path.join(html, "aero.bin")), key=os.path.getmtime)
    if not files:
        return [], []
    with open(files[-1], "rb") as f:
        b = f.read()
    if b[:4] != b"AER2":
        return [], []
    n_as, n_rw, n_ap = struct.unpack_from("<III", b, 4)
    o = 16
    for _ in range(n_as):
        o += 1
        o += 1 + b[o]
        o += 4
        (rings,) = struct.unpack_from("<H", b, o); o += 2
        for _ in range(rings):
            (n,) = struct.unpack_from("<H", b, o); o += 2 + n * 8
    rws = []
    for _ in range(n_rw):
        lat1, lon1, lat2, lon2, wid, length, flags = struct.unpack_from("<iiiiHHB", b, o)
        e1 = b[o + 21:o + 25].decode("latin1").strip()
        e2 = b[o + 25:o + 29].decode("latin1").strip()
        (ap,) = struct.unpack_from("<H", b, o + 29)
        o += 31
        rws.append((lat1 / 1e5, lon1 / 1e5, lat2 / 1e5, lon2 / 1e5, length, e1, e2, ap))
    aps = []
    for _ in range(n_ap):
        lat, lon, elev = struct.unpack_from("<iih", b, o); o += 10
        n = b[o]; ident = b[o + 1:o + 1 + n].decode("latin1"); o += 1 + n
        o += 1 + b[o]
        aps.append((ident, lat / 1e5, lon / 1e5, elev))
    return rws, aps


def long_runways(html, min_ft=3000):
    """[(airport, lat, lon, longest runway ft)] for airports with a runway of min_ft or longer"""
    rws, aps = read_aero(html)
    longest = {}
    for r in rws:
        if r[7] < len(aps) and r[4] >= min_ft:
            longest[r[7]] = max(longest.get(r[7], 0), r[4])
    return [(aps[i][0], aps[i][1], aps[i][2], ft) for i, ft in longest.items()]


def nearest(airports, lat, lon, min_ft, n=3):
    """the n nearest of long_runways() with a runway of min_ft or longer: [(airport, nm, bearing, ft)]"""
    out = []
    cl = math.cos(math.radians(lat))
    for ident, alat, alon, ft in airports:
        if ft < min_ft or abs(alat - lat) > 4:
            continue
        d = math.hypot((alon - lon) * 60 * cl, (alat - lat) * 60)
        out.append((d, ident, alat, alon, ft))
    out.sort()
    res = []
    for d, ident, alat, alon, ft in out[:n]:
        brg = math.degrees(math.atan2((alon - lon) * cl, alat - lat)) % 360
        res.append((ident, d, brg, ft))
    return res


def load_runways(html, rx):
    """[(airport, end ident, threshold lat, lon, unit east, unit north, elevation ft)]
    for both ends of every runway of 4,000 ft or longer within NEAR_NM of rx"""
    rws, aps = read_aero(html)
    if not rx:
        return []
    out = []
    for lat1, lon1, lat2, lon2, length, e1, e2, ap in rws:
        if length < 4000 or ap >= len(aps):
            continue
        ident, alat, alon, elev = aps[ap]
        if abs(alat - rx[0]) > NEAR_NM / 60 or abs(alon - rx[1]) > NEAR_NM / 60 / max(0.2, math.cos(math.radians(rx[0]))):
            continue
        cl = math.cos(math.radians(lat1))
        ex, ey = (lon2 - lon1) * 60 * cl, (lat2 - lat1) * 60
        ln = math.hypot(ex, ey)
        if ln < 0.1:
            continue
        ex, ey = ex / ln, ey / ln
        out.append((ident, e1, lat1, lon1, ex, ey, elev))
        out.append((ident, e2, lat2, lon2, -ex, -ey, elev))
    return out


class GoArounds:
    def __init__(self, runways, on_goaround):
        """on_goaround(hex, flight, airport, runway, t)"""
        self.on = on_goaround
        self.grid = {}
        for r in runways:
            self.grid.setdefault((int(math.floor(r[2] * 4)), int(math.floor(r[3] * 4))), []).append(r)
        self.final = {}      # hex -> {"ap", "rwy", "t", "min"}
        self.last = {}       # hex -> time of the last go-around reported

    def near(self, lat, lon):
        cy, cx = int(math.floor(lat * 4)), int(math.floor(lon * 4))
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                yield from self.grid.get((cy + dy, cx + dx), ())

    def update(self, a, t):
        """one aircraft from aircraft.json"""
        hexid = a.get("hex", "")
        lat, lon, alt, trk = a.get("lat"), a.get("lon"), a.get("alt_baro"), a.get("track")
        if not hexid or lat is None or a.get("seen_pos", 99) > 5:
            return
        f = self.final.get(hexid)
        if alt == "ground":
            self.final.pop(hexid, None)      # landed (or still on the runway)
            return
        if not isinstance(alt, (int, float)) or trk is None:
            return
        if f and t - f["t"] > 300:
            self.final.pop(hexid, None)
            f = None
        if f:
            agl = alt - f["elev"]
            if agl < f["min"]:
                f["min"] = agl
            rate = a.get("baro_rate", a.get("geom_rate", 0)) or 0
            if f["min"] < 1000 and agl > f["min"] + 500 and rate > 300:
                self.final.pop(hexid, None)
                if t - self.last.get(hexid, 0) > 600:
                    self.last[hexid] = t
                    self.on(hexid, (a.get("flight") or "").strip(), f["ap"], f["rwy"], t)
                return
        vx, vy = math.sin(math.radians(trk)), math.cos(math.radians(trk))
        cl = math.cos(math.radians(lat))
        for ap, rwy, tlat, tlon, ux, uy, elev in self.near(lat, lon):
            if vx * ux + vy * uy < 0.94:                 # track within 20 degrees
                continue
            tx, ty = (lon - tlon) * 60 * cl, (lat - tlat) * 60
            along = -(tx * ux + ty * uy)                 # nm before the threshold
            off = abs(tx * uy - ty * ux)
            agl = alt - elev
            if 0.3 < along < 6 and off < 0.8 and agl < 1500:
                if not f or f["ap"] != ap or f["rwy"] != rwy:
                    f = self.final[hexid] = {"ap": ap, "rwy": rwy, "t": t, "min": agl, "elev": elev}
                f["t"] = t
                f["min"] = min(f["min"], agl)
                return
