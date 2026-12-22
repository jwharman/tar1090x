"""FAA airport status and temporary flight restrictions for wasm1090-extras,
written to faa.json. Both are public FAA data and need no account:

  airport status   https://nasstatus.faa.gov/api/airport-status-information
                   ground stops, ground delay programs, arrival and departure
                   delays and closures at US airports, every 5 minutes
  TFRs             https://tfr.faa.gov: the shapes (its GeoServer), the list
                   (type of each), and each one's details (altitudes, times,
                   text) for those within 600 nm of the receiver, every 15
                   minutes; details are fetched again only when a TFR changes

faa.json:
  {"t": <unix s>,
   "delays": [[airport, kind, text], ...],   kind S ground stop, G ground delay
                                             program, D departure delays, A
                                             arrival delays, C closed, N closed
                                             to some traffic (a NOTAM)
   "tfrs": [[id, type, name, from, to, floor_ft, ceiling_ft, ceiling_agl,
             text, [lat, lon, lat, lon, ...]], ...]}   one row per shape;
                                             from/to unix s, 0 if not given
"""

import json
import math
import re
import threading
import time
import urllib.request
import xml.etree.ElementTree as ET
from calendar import timegm

STATUS_URL = "https://nasstatus.faa.gov/api/airport-status-information"
TFR_SHAPES = ("https://tfr.faa.gov/geoserver/TFR/ows?service=WFS&version=1.1.0&request=GetFeature"
              "&typeName=TFR:V_TFR_LOC&maxFeatures=1000&outputFormat=application/json&srsname=EPSG:4326")
TFR_LIST = "https://tfr.faa.gov/tfrapi/exportTfrList"
TFR_DETAIL = "https://tfr.faa.gov/download/detail_{}.xml"
DETAIL_NM = 600


def local(tag):
    return tag.rsplit("}", 1)[-1]


def kids(el, name):
    return [c for c in el if local(c.tag) == name]


def txt(el, name):
    for c in el.iter():
        if local(c.tag) == name and c.text:
            return " ".join(c.text.split())
    return ""


def dist_nm(lat1, lon1, lat2, lon2):
    p1, p2 = math.radians(lat1), math.radians(lat2)
    a = math.sin((p2 - p1) / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(math.radians(lon2 - lon1) / 2) ** 2
    return 3440.065 * 2 * math.asin(min(1, math.sqrt(a)))


def utc(s):
    """'2026-12-22T01:45:00' (UTC) -> unix s"""
    m = re.match(r"(\d{4})-(\d\d)-(\d\d)T(\d\d):(\d\d)(?::(\d\d))?", s or "")
    if not m:
        return 0
    return timegm(tuple(int(v or 0) for v in m.groups()))


def notam_text(reason):
    """'!LAX 05/277 LAX AD AP CLSD TO ... 2605271826-2705281600' -> 'AD AP CLSD TO ...'"""
    r = re.sub(r"^!\w+ \d+/\d+ \w+ ", "", reason or "")
    r = re.sub(r"\s*\d{10}-\d{10}(EST)?$", "", r)
    return r.strip()


def parse_status(xml, icao):
    """the airport status XML -> [[airport, kind, text], ...]"""
    root = ET.fromstring(xml)
    out = []
    for lst in root.iter():
        name = local(lst.tag)
        if not name.endswith("_List"):
            continue
        for item in lst:
            ap = txt(item, "ARPT")
            if not ap:
                continue
            reason = txt(item, "Reason")
            ap = icao(ap)
            if name == "Ground_Stop_List":
                out.append([ap, "S", f"Ground stop until {txt(item, 'End_Time') or 'further notice'}" + (f": {reason}" if reason else "")])
            elif name == "Ground_Delay_List":
                t = "Ground delay program"
                if txt(item, "Avg"):
                    t += f", average {txt(item, 'Avg')}"
                if txt(item, "Max"):
                    t += f", up to {txt(item, 'Max')}"
                out.append([ap, "G", t + (f": {reason}" if reason else "")])
            elif name == "Arrival_Departure_Delay_List":
                for ad in kids(item, "Arrival_Departure"):
                    dep = (ad.get("Type") or "").lower().startswith("dep")
                    t = f"{'Departure' if dep else 'Arrival'} delays {txt(ad, 'Min')} to {txt(ad, 'Max')}"
                    if txt(ad, "Trend"):
                        t += f", {txt(ad, 'Trend').lower()}"
                    out.append([ap, "D" if dep else "A", t + (f": {reason}" if reason else "")])
            elif name == "Airport_Closure_List":
                r = notam_text(reason)
                until = txt(item, "Reopen").rstrip(".")
                some = " CLSD TO " in f" {r} " or " EXC " in f" {r} "
                out.append([ap, "N" if some else "C", (r if some else "Closed") + (f", until {until}" if until else "")
                            + ("" if some else (f": {r}" if r else ""))])
    return out


def parse_detail(xml):
    """a TFR's XNOTAM details -> {"name", "from", "to", "lo", "hi", "agl", "text"}"""
    root = ET.fromstring(xml)
    eff = [utc(e.text) for e in root.iter() if local(e.tag) == "dateEffective" and e.text]
    exp = [utc(e.text) for e in root.iter() if local(e.tag) == "dateExpire" and e.text]
    hi, lo, agl = 0, None, 0
    for e in root.iter():
        if local(e.tag) != "aseTFRArea":
            continue
        try:
            up = float(txt(e, "valDistVerUpper") or 0) * (100 if txt(e, "uomDistVerUpper") == "FL" else 1)
            dn = float(txt(e, "valDistVerLower") or 0) * (100 if txt(e, "uomDistVerLower") == "FL" else 1)
        except ValueError:
            continue
        if up > hi:
            hi, agl = up, 1 if txt(e, "codeDistVerUpper") == "HEI" else 0
        lo = dn if lo is None else min(lo, dn)
    text = re.sub(r"^!FDC \S+ \w+ \w\w\.\.", "", txt(root, "txtDescrUSNS") or txt(root, "txtDescrTraditional"))
    return {"name": txt(root, "txtLocalName"), "from": min(eff) if eff else 0,
            "to": max(exp) if exp else 0, "lo": round(lo or 0), "hi": round(hi), "agl": agl,
            "text": text if len(text) <= 1500 else text[:1497].rsplit(" ", 1)[0] + "..."}


class Faa:
    def __init__(self, airports, rx, log, write, ua, status=True, tfrs=True):
        """airports: {ident: (lat, lon)}; rx: a callable giving (lat, lon) or None;
        write(name, obj) writes a file for the page; ua: the User-Agent"""
        self.airports, self.rx, self.log, self.write, self.ua = airports, rx, log, write, ua
        self.do_status, self.do_tfrs = status, tfrs
        self.delays, self.tfrs = [], []
        self.known = False  # the airport status has been read
        self.extra = None   # a callable giving more delays: TFMS programs from swim.py
        self.details = {}          # id -> (last modified, details)
        self.errors = {}

    def get(self, url, timeout=30):
        req = urllib.request.Request(url, headers={"User-Agent": self.ua, "Accept": "*/*"})
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.read()

    def icao(self, code):
        for c in ("K" + code, "P" + code, code):
            if c in self.airports:
                return c
        return ("K" + code) if len(code) == 3 else code

    def failed(self, what, e):
        if self.errors.get(what) != str(e):
            self.log(f"FAA {what}: {e}")
        self.errors[what] = str(e)

    def update_status(self):
        try:
            self.delays = parse_status(self.get(STATUS_URL), self.icao)
            self.known = True
            self.errors.pop("status", None)
        except Exception as e:
            self.failed("status", e)

    def update_tfrs(self):
        try:
            shapes = json.loads(self.get(TFR_SHAPES, 60))
            types = {t.get("notam_id", ""): t.get("type", "") for t in json.loads(self.get(TFR_LIST))}
        except Exception as e:
            self.failed("TFRs", e)
            return
        self.errors.pop("TFRs", None)
        rx = self.rx()
        rows = []
        for f in shapes.get("features", []):
            p = f.get("properties", {})
            nid = (p.get("NOTAM_KEY") or "").split("-")[0]
            geom = f.get("geometry") or {}
            c = geom.get("coordinates") or []
            rings = [c[0]] if geom.get("type") == "Polygon" and c else \
                [poly[0] for poly in c if poly] if geom.get("type") == "MultiPolygon" else []
            rings = [r for r in rings if len(r) >= 3]
            if not nid or not rings:
                continue
            all_pts = []
            for ring in rings:
                pts = []
                for lon, lat in ring[:400]:
                    pts += [round(lat, 4), round(lon, 4)]
                all_pts.append(pts)
            pts = all_pts[0]
            d = {"name": p.get("TITLE", ""), "from": 0, "to": 0, "lo": 0, "hi": 0, "agl": 0, "text": ""}
            near = rx and dist_nm(rx[0], rx[1], pts[0], pts[1]) <= DETAIL_NM
            mod = p.get("LAST_MODIFICATION_DATETIME", "")
            if near:
                have = self.details.get(nid)
                if not have or have[0] != mod:
                    try:
                        self.details[nid] = (mod, parse_detail(self.get(TFR_DETAIL.format(nid.replace("/", "_")))))
                        time.sleep(1)
                    except Exception as e:
                        self.failed(f"TFR {nid}", e)
                if nid in self.details:
                    d.update({k: v for k, v in self.details[nid][1].items() if k != "name"})
            for pts in all_pts:
                rows.append([nid, types.get(nid, p.get("LEGAL", "")), d["name"] or p.get("TITLE", ""), d["from"], d["to"],
                             d["lo"], d["hi"], d["agl"], d["text"], pts])
        self.tfrs = rows

    def snapshot(self):
        delays = list(self.delays)
        if self.extra:   # TFMS ground stops and delay programs (swim.py), where the status page has none
            have = {(d[0], d[1]) for d in delays}
            try:
                delays += [d for d in self.extra() if (d[0], d[1]) not in have]
            except Exception as e:
                self.log(f"FAA: TFMS programs not added: {e}")
        return {"t": round(time.time()), "delays": delays, "tfrs": self.tfrs}

    def run(self):
        last_status = last_tfr = 0
        while True:
            t = time.time()
            changed = False
            if self.do_status and t - last_status >= 300:
                last_status = t
                self.update_status()
                changed = True
            if self.do_tfrs and t - last_tfr >= 900:
                last_tfr = t
                self.update_tfrs()
                changed = True
            if changed:
                try:
                    self.write("faa.json", self.snapshot())
                except Exception as e:
                    self.log("faa.json:", e)
            time.sleep(10)

    def start(self):
        if self.do_status or self.do_tfrs:
            threading.Thread(target=self.run, daemon=True, name="faa").start()
