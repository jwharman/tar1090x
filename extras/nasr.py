"""Filed routes as points on the map, from the FAA's own data (NASR, public, no account).

Every 28 days the FAA publishes its fixes, navaids, airways and departure (DP/SID) and
arrival (STAR) procedures as CSV files:

  https://nfdc.faa.gov/webContent/28DaySub/extra/<26_Nov_2026>_<FIX|NAV|AWY|DP|STAR>_CSV.zip

(about 7 MB in all). Nasr fetches the current edition into the state folder once per
cycle and turns an FAA route text such as

  KBNA.KRSTA4.OLSIE..IIU..HEVAN..BONNT.VEECK5.KORD/2241

into [[name, lat, lon], ...]: airports (from the plotter's aero.bin), fixes and navaids
looked up by name (the one nearest the point before, as names repeat), airways
expanded between the fixes where the flight joins and leaves them, procedures expanded
along their body and the named transition, navaid radial and distance points
("ACT347015": 15 nm on the 347 degree magnetic radial of ACT) and latitude/longitude
points ("3510N09712W"). Names it cannot place are left out; the line then goes straight
from the last known point to the next."""
import csv
import datetime
import glob
import io
import math
import os
import re
import threading
import time
import urllib.request
import zipfile

KINDS = ("FIX", "NAV", "AWY", "DP", "STAR")
URL = "https://nfdc.faa.gov/webContent/28DaySub/extra/{date}_{kind}_CSV.zip"
CYCLE0 = datetime.date(2026, 11, 26)   # an effective date; editions follow every 28 days

RADIAL = re.compile(r"^([A-Z]{2,3})(\d{3})(\d{3})$")
LATLON_SLASH = re.compile(r"\b(\d{2}(?:\d{2})?[NS])/(\d{3}(?:\d{2})?[EW])\b")
LATLON = re.compile(r"^(\d{2})(\d{2})?([NS])(\d{3})(\d{2})?([EW])$")


def edition(day=None):
    """the effective date of the NASR edition in force on day"""
    day = day or datetime.datetime.utcnow().date()
    return CYCLE0 + datetime.timedelta(days=28 * ((day - CYCLE0).days // 28))


def nm_between(a, b):
    la1, lo1, la2, lo2 = map(math.radians, (a[0], a[1], b[0], b[1]))
    h = math.sin((la2 - la1) / 2) ** 2 + math.cos(la1) * math.cos(la2) * math.sin((lo2 - lo1) / 2) ** 2
    return 2 * 3440.065 * math.asin(min(1, math.sqrt(h)))


def project(lat, lon, brg, nm):
    """the point nm along the true bearing brg from (lat, lon)"""
    d, t = nm / 3440.065, math.radians(brg)
    la1, lo1 = math.radians(lat), math.radians(lon)
    la2 = math.asin(math.sin(la1) * math.cos(d) + math.cos(la1) * math.sin(d) * math.cos(t))
    lo2 = lo1 + math.atan2(math.sin(t) * math.sin(d) * math.cos(la1), math.cos(d) - math.sin(la1) * math.sin(la2))
    return math.degrees(la2), (math.degrees(lo2) + 540) % 360 - 180


def _rows(zf, name, cols):
    with zf.open(name) as f:
        r = csv.reader(io.TextIOWrapper(f, encoding="latin1"))
        head = next(r)
        ix = [head.index(c) for c in cols]
        for row in r:
            if len(row) > max(ix):
                yield [row[i].strip() for i in ix]


class Nasr:
    def __init__(self, folder, airports, log=print, ua="tar1090x-extras/1.0"):
        self.folder = folder          # where the zips are kept
        self.airports = airports      # {ident: (lat, lon)} from aero.bin
        self.log, self.ua = log, ua
        self.points = {}              # name -> [(lat, lon, magvar east)]
        self.airways = {}             # id -> [[names in order], ...]
        self.procs = {}               # (kind, code) -> [names]: kind "DB"/"DT" (SID body/transition), "SB"/"ST" (STAR)
        self.proc_names = set()       # "KRSTA4", "VEECK5"
        self.bodies = {}              # ("DB"|"SB", name) -> [branches]
        self.loaded = None            # edition loaded
        self.lock = threading.Lock()

    # ---- the data ---------------------------------------------------------------------------
    def fetch(self, ed):
        """the edition's zips in folder/<date>/, downloading what is missing; True when all are there"""
        d = os.path.join(self.folder, ed.isoformat())
        os.makedirs(d, exist_ok=True)
        for kind in KINDS:
            path = os.path.join(d, kind + ".zip")
            if os.path.exists(path):
                continue
            ok = False
            for date in (ed.strftime("%d_%b_%Y"), f"{ed.day}_{ed.strftime('%b_%Y')}"):
                try:
                    req = urllib.request.Request(URL.format(date=date, kind=kind), headers={"User-Agent": self.ua})
                    with urllib.request.urlopen(req, timeout=120) as r:
                        data = r.read()
                    zipfile.ZipFile(io.BytesIO(data)).testzip()
                    with open(path + ".tmp", "wb") as f:
                        f.write(data)
                    os.replace(path + ".tmp", path)
                    ok = True
                    break
                except Exception as e:
                    err = e
            if not ok:
                self.log(f"FAA route data {ed} {kind} not fetched: {err}")
                return False
        return True

    def load(self, d):
        """read the zips in folder d"""
        points, airways, procs, names = {}, {}, {}, set()
        with zipfile.ZipFile(os.path.join(d, "FIX.zip")) as z:
            for fid, lat, lon in _rows(z, "FIX_BASE.csv", ["FIX_ID", "LAT_DECIMAL", "LONG_DECIMAL"]):
                if fid and lat and lon:
                    points.setdefault(fid, []).append((float(lat), float(lon), 0.0))
        with zipfile.ZipFile(os.path.join(d, "NAV.zip")) as z:
            for nid, lat, lon, var, hem in _rows(z, "NAV_BASE.csv", ["NAV_ID", "LAT_DECIMAL", "LONG_DECIMAL", "MAG_VARN", "MAG_VARN_HEMIS"]):
                if nid and lat and lon:
                    v = float(var) if var else 0.0
                    points.setdefault(nid, []).append((float(lat), float(lon), -v if hem == "W" else v))
        with zipfile.ZipFile(os.path.join(d, "AWY.zip")) as z:
            for aid, s in _rows(z, "AWY_BASE.csv", ["AWY_ID", "AIRWAY_STRING"]):
                if aid and s:
                    airways.setdefault(aid, []).append(s.split())
        for kind, fname, code_col in (("D", "DP.zip", "DP_COMPUTER_CODE"), ("S", "STAR.zip", "STAR_COMPUTER_CODE")):
            seqs = {}
            with zipfile.ZipFile(os.path.join(d, fname)) as z:
                rte = "DP_RTE.csv" if kind == "D" else "STAR_RTE.csv"
                for code, portion, rname, tcode, seq, pt in _rows(z, rte, [code_col, "ROUTE_PORTION_TYPE", "ROUTE_NAME", "TRANSITION_COMPUTER_CODE", "POINT_SEQ", "POINT"]):
                    if not pt:
                        continue
                    if portion == "BODY":
                        key = (kind + "B", code, rname)
                    else:
                        key = (kind + "T", tcode or code, "")
                    seqs.setdefault(key, []).append((int(seq or 0), pt))
            for (k, code, body), pts in seqs.items():
                pts.sort()
                procs.setdefault((k, code), []).append([p for _, p in pts])
                for part in code.split("."):
                    if part and part[-1].isdigit():
                        names.add(part)
        bodies = {}
        for (k, code), v in procs.items():
            if k in ("DB", "SB"):
                bodies.setdefault((k, code.split(".")[0 if k == "DB" else -1]), []).extend(v)
        with self.lock:
            self.points, self.airways, self.procs, self.proc_names, self.bodies = points, airways, procs, names, bodies
        self.log(f"FAA route data: {len(points)} fixes and navaids, {len(airways)} airways, {len(names)} procedures")

    def update(self):
        """have the edition in force loaded (the one before while a new one is not out yet)"""
        ed = edition()
        if self.loaded == ed:
            return
        for e in (ed, ed - datetime.timedelta(days=28)):
            if self.loaded == e:
                return
            if self.fetch(e):
                try:
                    self.load(os.path.join(self.folder, e.isoformat()))
                    self.loaded = e
                except Exception as ex:
                    self.log(f"FAA route data {e} not read: {ex}")
                    continue
                for old in glob.glob(os.path.join(self.folder, "*")):   # keep only this edition
                    if os.path.basename(old) != e.isoformat() and os.path.isdir(old):
                        for f in glob.glob(os.path.join(old, "*")):
                            os.remove(f)
                        os.rmdir(old)
                return

    def run(self):
        while True:
            try:
                self.update()
            except Exception as e:
                self.log(f"FAA route data: {e}")
            time.sleep(6 * 3600)

    # ---- one route --------------------------------------------------------------------------
    def place(self, name, near):
        """(lat, lon, magvar) for a fix, navaid or airport name, the one nearest near"""
        c = list(self.points.get(name, []))
        for ap in (name, "K" + name) if len(name) == 3 else (name,):
            if ap in self.airports:
                c.append((self.airports[ap][0], self.airports[ap][1], 0.0))
        if not c:
            return None
        return min(c, key=lambda p: nm_between(p, near)) if near and len(c) > 1 else c[0]

    def point(self, tok, near):
        """[name, lat, lon] for one token that names a single point, or None"""
        p = self.place(tok, near)
        if p:
            return [tok, p[0], p[1]]
        m = RADIAL.match(tok)
        if m:
            nav = self.place(m.group(1), near)
            if nav:
                lat, lon = project(nav[0], nav[1], int(m.group(2)) + nav[2], int(m.group(3)))
                return [tok, lat, lon]
        m = LATLON.match(tok)
        if m:
            lat = int(m.group(1)) + int(m.group(2) or 0) / 60
            lon = int(m.group(4)) + int(m.group(5) or 0) / 60
            return [tok, -lat if m.group(3) == "S" else lat, -lon if m.group(6) == "W" else lon]
        return None

    def proc_points(self, tok, before, after):
        """the fixes of a procedure: a SID's body and its transition to the fix after it, or a
        STAR's transition from the fix before it and its body"""
        def common(seqs, head):
            """the part every runway's branch shares: the start of a STAR's, the end of a SID's"""
            if not seqs:
                return []
            seqs = [s if head else s[::-1] for s in seqs]
            n = 0
            while all(len(s) > n and s[n] == seqs[0][n] for s in seqs):
                n += 1
            out = seqs[0][:n]
            return out if head else out[::-1]
        sid_t = self.procs.get(("DT", f"{tok}.{after}"), []) if after else []
        sid_b = self.bodies.get(("DB", tok), [])
        if sid_t or sid_b:
            t = sid_t[0] if sid_t else []
            b = common(sid_b, False)
            return b + [p for p in t if not b or p != b[-1]]
        star_t = self.procs.get(("ST", f"{before}.{tok}"), []) if before else []
        star_b = self.bodies.get(("SB", tok), [])
        t = star_t[0] if star_t else []
        b = common(star_b, True)
        return t + [p for p in b if not t or p != t[-1]]

    def resolve(self, text, origin="", dest=""):
        """[[name, lat, lon], ...] along an FAA route text"""
        with self.lock:
            if not self.points:
                return []
            text = LATLON_SLASH.sub(r"\1\2", text.strip())      # "3705N/10222W" is one point
            toks = [t.split("/")[0] for t in text.split(".")]
            toks = [t for t in toks if t]                     # ".." (direct) and "/" (vectors) leave no token
            out, unsure = [], set()   # unsure: indexes of names found in more than one place

            def add(p):
                if p and (not out or out[-1][0] != p[0]):
                    base = RADIAL.match(p[0])
                    if len(self.points.get(base.group(1) if base and p[0] not in self.points else p[0], ())) > 1:
                        unsure.add(len(out))
                    out.append([p[0], round(p[1], 4), round(p[2], 4)])

            near = None
            if origin and origin in self.airports:
                near = self.airports[origin]
            for i, tok in enumerate(toks):
                before = toks[i - 1] if i else ""
                after = toks[i + 1] if i + 1 < len(toks) else ""
                last = (out[-1][1], out[-1][2]) if out else near
                if tok in self.airways and before and after:          # an airway between two fixes
                    for seq in self.airways[tok]:
                        if before in seq and after in seq:
                            a, b = seq.index(before), seq.index(after)
                            part = seq[a:b + 1] if a <= b else seq[b:a + 1][::-1]
                            for name in part[1:-1]:
                                add(self.point(name, (out[-1][1], out[-1][2]) if out else last))
                            break
                    continue
                if tok in self.proc_names and not self.points.get(tok):   # a SID or a STAR
                    for name in self.proc_points(tok, before, after):
                        add(self.point(name, (out[-1][1], out[-1][2]) if out else last))
                    continue
                add(self.point(tok, last))
            if dest and dest in self.airports and (not out or out[-1][0] != dest):
                add([dest, self.airports[dest][0], self.airports[dest][1]])
            # drop points that jump far off the line: a name found in several places, placed wrongly
            # (a name found once is where it is: an out-and-back route turns at it)
            keep = []
            for i, p in enumerate(out):
                if 0 < i < len(out) - 1 and i in unsure:
                    a, b = keep[-1] if keep else out[i - 1], out[i + 1]
                    if nm_between(a[1:], p[1:]) + nm_between(p[1:], b[1:]) > 3 * nm_between(a[1:], b[1:]) + 150:
                        continue
                keep.append(p)
            return keep
