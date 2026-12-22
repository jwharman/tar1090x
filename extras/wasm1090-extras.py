#!/usr/bin/env python3
"""wasm1090-extras: server-side helpers for the WebAssembly plotter (wasm1090).

Reads readsb's aircraft.json every second and writes, for the plotter to fetch
as <instance>/extras/<file>:

  range.json    the furthest position in each 2-degree direction over the last
                days (EXTRAS_RANGE_DAYS, default 7) for aircraft below 10,000 ft,
                10,000 to 25,000 ft and above 25,000 ft
  seen.json     today's counts (aircraft, types, operators) and the interesting
                aircraft: military or noted in the aircraft database, helicopters,
                very high (50,000 ft and over) or very fast (650 kt and over) ones, types rarely seen here, and aircraft
                seen here for the first time
  compare.json  only when COMPARE_URL is set: what an aggregator sees around the
                receiver against what this receiver hears
  routes/xx.json  with FAA SWIM: each aircraft's filed route, the fixes ahead and the route as
                  points on the map (nasr.py, from the FAA's fixes, airways and procedures),
                  by the first two hex digits
  flights.json  only when FAA SWIM is set up (swim.py): FAA flight plans,
                reported arrivals and departures, ATIS, departure clearances
  surface.json  only when FAA SWIM is set up: the aircraft the FAA's surface
                radar sees at airports near the receiver, every 3 s
  tracks.json   only when FAA SWIM is set up: approach control radar tracks
                (STDDS TAIS) and TFMS position reports near the receiver,
                every 3 s; the map draws the aircraft not heard here
  faa.json      FAA airport delays and temporary flight restrictions (faa.py),
                public data, unless FAA_STATUS and FAA_TFR are 0
  history/<xx>.json  each aircraft's recent flights here (HISTORY_DAYS, default
                30), by the first two characters of its hex address

It also keeps a flight log (flightlog.py): every flight heard and every arrival
and departure the FAA reported, for LOG_DAYS (default 365) in a database in
EXTRAS_STATE, searched by the page log.html through extras/log.

Go-arounds near the receiver (approach.py) go in seen.json and, like FAA SWIM
diversions, can be sent as alerts.

It can also send alerts for emergency squawks (7500, 7600, 7700) and for a watch
list, to ntfy, a Discord or Slack webhook, or email. Nothing is sent anywhere
until those settings are filled in.

Only the Python standard library is used. Settings come from the environment
(see wasm1090-extras.default); state is kept in EXTRAS_STATE so a restart keeps
the day's counts and the range history.
"""

import glob
import gzip
import json
import math
import os
import signal
import smtplib
import sys
import threading
import time
import urllib.error
import urllib.request
from collections import OrderedDict
from email.message import EmailMessage


def env(name, default=""):
    return os.environ.get(name, default).strip()


AIRCRAFT = env("EXTRAS_AIRCRAFT", "/run/readsb/aircraft.json")
RECEIVER = env("EXTRAS_RECEIVER", "/run/readsb/receiver.json")
OUT = env("EXTRAS_OUT", "/run/wasm1090-extras")
STATE = env("EXTRAS_STATE", "/var/lib/wasm1090-extras")
DB = env("EXTRAS_DB", "auto")
HTML = env("EXTRAS_HTML", "/usr/local/share/tar1090/html")
if "EXTRAS_HTML" not in os.environ and not os.path.isdir(HTML) and os.path.isdir(HTML + "-webroot"):
    HTML += "-webroot"  # the map is the webroot instance, served at the site root
RANGE_DAYS = int(env("EXTRAS_RANGE_DAYS", "7") or 7)

ALERT_EMERGENCY = env("ALERT_EMERGENCY", "1") == "1"
ALERT_DIVERT = env("ALERT_DIVERT", "1") == "1"   # FAA SWIM diversions
ALERT_GOAROUND = env("ALERT_GOAROUND", "1") == "1"
FAA_STATUS = env("FAA_STATUS", "1") == "1"      # airport delays from nasstatus.faa.gov
FAA_TFR = env("FAA_TFR", "1") == "1"            # TFRs from tfr.faa.gov
HISTORY_DAYS = int(env("HISTORY_DAYS", "30") or 0)
LOG_DAYS = int(env("LOG_DAYS", "365") or 0)       # the flight log (flightlog.py); 0: off
LOG_PORT = int(env("LOG_PORT", "30981") or 30981)  # on 127.0.0.1; the web server's extras/log goes there
# Seen today reasons that also send an alert (once a day per aircraft): military, interesting
# (government and others noted in the aircraft database), rare (a type seen on two days or
# fewer in 30), new type (never seen here before), loitering (30 minutes or more in one area)
ALERT_SPECIAL = [w.strip().lower() for w in env("ALERT_SPECIAL", "military,interesting,rare,new type,loitering").split(",") if w.strip()]
ALERT_TYPES = [w.strip().upper() for w in env("ALERT_TYPES").replace(";", ",").split(",") if w.strip()]   # always alert for these types
ALERT_WATCH = [w.strip().upper() for w in env("ALERT_WATCH").replace(";", ",").split(",") if w.strip()]
ALERT_NTFY = env("ALERT_NTFY")
ALERT_WEBHOOK = env("ALERT_WEBHOOK")
ALERT_EMAIL_TO = env("ALERT_EMAIL_TO")
SMTP_HOST = env("SMTP_HOST")
SMTP_PORT = int(env("SMTP_PORT", "587") or 587)
SMTP_USER = env("SMTP_USER")
SMTP_PASS = env("SMTP_PASS")
SMTP_FROM = env("SMTP_FROM") or SMTP_USER
SMTP_TLS = env("SMTP_TLS", "starttls")
ALERT_COOLDOWN = float(env("ALERT_COOLDOWN_MIN", "30") or 30) * 60
ALERT_LINK = env("ALERT_LINK")          # e.g. https://example.com/wasm1090/ ; ?icao=<hex> is added

COMPARE_URL = env("COMPARE_URL")        # e.g. https://opendata.adsb.fi/api/v2/lat/{lat}/lon/{lon}/dist/{nm}
COMPARE_NAME = env("COMPARE_NAME", "Aggregator")
COMPARE_RADIUS = float(env("COMPARE_RADIUS_NM", "100") or 100)
COMPARE_INTERVAL = max(10.0, float(env("COMPARE_INTERVAL_S", "15") or 15))

USER_AGENT = "wasm1090-extras/1.0"
BINS = 180
BANDS = ((10000, "below 10,000 ft"), (25000, "10,000 to 25,000 ft"), (10 ** 9, "above 25,000 ft"))
EMERGENCY_SQUAWKS = {"7500": "hijack", "7600": "radio failure", "7700": "emergency"}


def log(*args):
    print(*args, flush=True)


def write_json(name, obj):
    os.makedirs(OUT, exist_ok=True)
    path = os.path.join(OUT, name)
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(obj, f, separators=(",", ":"))
    os.chmod(tmp, 0o644)
    os.replace(tmp, path)


def dist_nm(lat1, lon1, lat2, lon2):
    p1, p2 = math.radians(lat1), math.radians(lat2)
    a = math.sin((p2 - p1) / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(math.radians(lon2 - lon1) / 2) ** 2
    return 3440.065 * 2 * math.asin(min(1, math.sqrt(a)))


def bearing(lat1, lon1, lat2, lon2):
    p1, p2, dl = math.radians(lat1), math.radians(lat2), math.radians(lon2 - lon1)
    y = math.sin(dl) * math.cos(p2)
    x = math.cos(p1) * math.sin(p2) - math.sin(p1) * math.cos(p2) * math.cos(dl)
    return (math.degrees(math.atan2(y, x)) + 360) % 360


def today():
    return time.strftime("%Y-%m-%d", time.localtime())


# ---- the aircraft database tar1090 serves (db-*/<prefix>.js, gzip JSON) -----------------------
class AircraftDB:
    def __init__(self):
        self.folder = self.find()
        self.files = OrderedDict()   # a few prefix files at a time
        self.types = {}
        self.cache = OrderedDict()
        if self.folder:
            try:
                self.types = self.read("icao_aircraft_types2") or {}
            except Exception as e:
                log("aircraft types:", e)
            log("aircraft database:", self.folder)
        else:
            log("no aircraft database found; types and registrations will be missing")

    @staticmethod
    def find():
        if DB and DB != "auto":
            return DB if os.path.isdir(DB) else ""
        found = sorted(glob.glob(os.path.join(HTML, "db-*")), key=os.path.getmtime)
        return found[-1] if found else ""

    def read(self, name):
        path = os.path.join(self.folder, name + ".js")
        if not os.path.exists(path):
            return None
        with open(path, "rb") as f:
            raw = f.read()
        if raw[:2] == b"\x1f\x8b":
            raw = gzip.decompress(raw)
        return json.loads(raw)

    def file(self, prefix):
        if prefix in self.files:
            self.files.move_to_end(prefix)
            return self.files[prefix]
        try:
            d = self.read(prefix)
        except Exception:
            d = None
        self.files[prefix] = d
        while len(self.files) > 12:
            self.files.popitem(last=False)
        return d

    def lookup(self, hexid):
        """(registration, type, flags, description) or blanks."""
        h = hexid.upper()
        if h in self.cache:
            return self.cache[h]
        rec = ("", "", "", "")
        if self.folder and len(h) == 6 and not h.startswith("~"):
            level = 1
            while level <= 5:
                d = self.file(h[:level])
                if not d:
                    break
                r = d.get(h[level:])
                if r:
                    reg, typ, flags = (r + [None, None, None])[:3]
                    desc = (self.types.get(typ) or [None, ""])[1] if typ else ""
                    rec = (reg or "", typ or "", flags or "", desc or "")
                    break
                if h[:level + 1] in d.get("children", []):
                    level += 1
                else:
                    break
        self.cache[h] = rec
        while len(self.cache) > 20000:
            self.cache.popitem(last=False)
        return rec


# ---- alerts ----------------------------------------------------------------------------------
def light(a, info):
    """a light aircraft or a helicopter (ADS-B category, else the aircraft database's description)"""
    cat = a.get("category") or ""
    if cat:
        return cat in ("A1", "A7") or cat[0] == "B"
    desc = info.get("desc") or ""
    return desc[:1] == "H" or desc[2:3] == "P"


def send_alert(title, text, hexid=""):
    link = f"{ALERT_LINK.rstrip('/')}/?icao={hexid}" if ALERT_LINK and hexid else ""
    body = f"{text}\n{link}" if link else text

    def run():
        if ALERT_NTFY:
            try:
                headers = {"Title": title, "Tags": "airplane", "User-Agent": USER_AGENT}
                if link:
                    headers["Click"] = link
                urllib.request.urlopen(urllib.request.Request(ALERT_NTFY, data=text.encode(), headers=headers), timeout=15).close()
            except Exception as e:
                log("ntfy alert failed:", e)
        if ALERT_WEBHOOK:
            try:
                msg = f"**{title}**\n{body}"
                data = json.dumps({"content": msg, "text": msg}).encode()
                urllib.request.urlopen(urllib.request.Request(ALERT_WEBHOOK, data=data, headers={
                    "Content-Type": "application/json", "User-Agent": USER_AGENT}), timeout=15).close()
            except Exception as e:
                log("webhook alert failed:", e)
        if ALERT_EMAIL_TO and SMTP_HOST:
            try:
                m = EmailMessage()
                m["Subject"], m["From"], m["To"] = title, SMTP_FROM, ALERT_EMAIL_TO
                m.set_content(body)
                if SMTP_TLS == "ssl":
                    s = smtplib.SMTP_SSL(SMTP_HOST, SMTP_PORT, timeout=20)
                else:
                    s = smtplib.SMTP(SMTP_HOST, SMTP_PORT, timeout=20)
                    if SMTP_TLS == "starttls":
                        s.starttls()
                if SMTP_USER:
                    s.login(SMTP_USER, SMTP_PASS)
                s.send_message(m)
                s.quit()
            except Exception as e:
                log("email alert failed:", e)

    if ALERT_NTFY or ALERT_WEBHOOK or (ALERT_EMAIL_TO and SMTP_HOST):
        threading.Thread(target=run, daemon=True).start()
        log("alert:", title, "-", text)


# ---- the service ------------------------------------------------------------------------------
class Extras:
    def __init__(self):
        self.db = AircraftDB()
        self.ap_rows = None                    # flights.json's airports: ATIS, runway configuration
        self.atis_first = {}                   # airport -> its row in ap_rows when its ATIS last changed
        self.book = None                       # the flight log, once started (a SWIM diversion may come before)
        self.rx = None
        self.rx_read = 0
        self.last_mtime = 0
        self.alerted = {}                      # hex -> time last alerted
        self.compare_at = 0
        self.dirty_range = True
        self.load_state()
        self.swim = None
        self.start_swim()
        self.goarounds = self.faa = None
        for start in (self.start_faa, self.start_goarounds):
            try:
                start()
            except Exception as e:
                log(f"{start.__name__[6:]} not started: {e}")
        self.load_history()
        try:
            self.start_log()
        except Exception as e:
            self.book = None
            log("flight log not started:", e)

    def start_log(self):
        if LOG_DAYS <= 0:
            return
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import flightlog
        if self.rx is None:
            self.read_receiver()
        os.makedirs(STATE, exist_ok=True)
        dist = lambda lat, lon: dist_nm(self.rx[0], self.rx[1], lat, lon) if self.rx else None
        self.book = flightlog.FlightLog(os.path.join(STATE, "flightlog.db"), LOG_DAYS, self.db, dist, log)
        n = self.book.import_history({h: self.hist_past.get(h, []) + self.hist_today.get(h, []) for h in set(self.hist_past) | set(self.hist_today)})
        if n:
            log(f"flight log: {n} flights taken from history")
        try:
            self.book.serve(LOG_PORT)
        except OSError as e:
            log(f"flight log: kept, but not searchable: port {LOG_PORT}: {e}")

    def write_log(self):
        """the last minute into the flight log"""
        if not self.book:
            return
        plans, events = {}, []
        if self.swim:
            plans = self.swim.flights
            with self.swim.lock:
                events = [dict(e) for e in self.swim.events.values()]
        self.book.flush(plans, events, self.board_info())

    def board_info(self):
        """what the airport boards show besides the movements, for the board's replay (flightlog.INFO)"""
        info, js = {}, lambda x: json.dumps(x, separators=(",", ":"))
        if self.ap_rows is not None:
            # the same ATIS is sent again every minute or so: with the time it was first sent
            rows = {r[0]: r for r in self.ap_rows if r[3]}
            same = lambda a, b: b and a[1] == b[1] and a[3] == b[3]
            self.atis_first = {ap: self.atis_first[ap] if same(r, self.atis_first.get(ap)) else r for ap, r in rows.items()}
            info["atis"] = {ap: js(r[1:4]) for ap, r in self.atis_first.items()}
            info["rvr"] = {r[0]: r[4] for r in self.ap_rows if r[4]}
            info["cfg"] = {r[0]: r[5] for r in self.ap_rows if r[5]}
        if self.faa and self.faa.known:
            delays = {}
            for d in self.faa.snapshot()["delays"]:
                at = self.faa.airports.get(d[0])
                if at and self.rx and dist_nm(self.rx[0], self.rx[1], at[0], at[1]) <= 330:   # as far as the movements
                    delays.setdefault(d[0], []).append([d[1], d[2]])
            info["faa"] = {ap: js(l) for ap, l in delays.items()}
        return info

    def start_faa(self):
        if not (FAA_STATUS or FAA_TFR):
            return
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import faa
        import swim
        if self.rx is None:
            self.read_receiver()
        self.faa = faa.Faa(swim.load_airports(HTML), lambda: self.rx, log, write_json, USER_AGENT, FAA_STATUS, FAA_TFR)
        if self.swim and "TFMS" in swim.configured():   # TFMS ground stops and delay programs too
            self.faa.extra = self.swim.delays
        self.faa.start()

    def start_goarounds(self):
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import approach
        if self.rx is None:
            self.read_receiver()
        rws = approach.load_runways(HTML, self.rx)
        if rws:
            self.goarounds = approach.GoArounds(rws, self.went_around)

    def went_around(self, hexid, flight, ap, rwy, t):
        """an aircraft that went around: Seen today, and an alert"""
        info = dict(self.day_hex.get(hexid) or {}, flight=flight or (self.day_hex.get(hexid) or {}).get("flight", ""))
        self.flag(hexid, info, ["go-around"], t)
        if self.book:
            self.book.went_around(hexid, flight, ap, rwy, t)
        log(f"go-around: {flight or hexid} at {ap} runway {rwy}")
        if ALERT_GOAROUND:
            name = flight or info.get("reg") or hexid
            text = f"{name} went around at {ap} runway {rwy}"
            if info.get("type"):
                text += f", {info['type']}"
            send_alert(f"wasm1090: {name} go-around", text, hexid.lstrip("~"))

    # ---- each aircraft's flights here, by day ------------------------------------------------
    def load_history(self):
        """history/<day>.json in STATE: {hex: [[first seen, last seen, callsign, from, to], ...]}"""
        self.hist_today, self.hist_past = {}, {}
        self.hist_written = 0
        if HISTORY_DAYS <= 0:
            return
        folder = os.path.join(STATE, "history")
        days = sorted(glob.glob(os.path.join(folder, "????-??-??.json")))
        for path in days[-HISTORY_DAYS:]:
            day = os.path.basename(path)[:-5]
            try:
                with open(path) as f:
                    d = json.load(f)
            except Exception as e:
                log("history not read:", path, e)
                continue
            if day == self.day:
                self.hist_today = d
            else:
                for h, segs in d.items():
                    self.hist_past.setdefault(h, []).extend(segs)
        for path in days[:-HISTORY_DAYS]:
            try:
                os.remove(path)
            except OSError:
                pass

    def hist_note(self, hexid, flight, t):
        if HISTORY_DAYS <= 0 or hexid.startswith("~"):
            return
        segs = self.hist_today.setdefault(hexid, [])
        s = segs[-1] if segs else None
        if s is None or t - s[1] > 1200 or (flight and s[2] and flight != s[2]):
            s = [round(t), round(t), flight, "", ""]
            segs.append(s)
        s[1] = round(t)
        if flight and not s[2]:
            s[2] = flight
        if s[2] and not s[3] and self.swim:
            f = self.swim.flights.get(s[2])
            if f:
                s[3], s[4] = f.get("from", ""), f.get("to", "")

    def save_history(self, day=None):
        if HISTORY_DAYS <= 0:
            return
        folder = os.path.join(STATE, "history")
        os.makedirs(folder, exist_ok=True)
        tmp = os.path.join(folder, "today.tmp")
        with open(tmp, "w") as f:
            json.dump(self.hist_today, f, separators=(",", ":"))
        os.replace(tmp, os.path.join(folder, (day or self.day) + ".json"))

    def write_history(self):
        """history/<xx>.json for the page: newest flight first, at most 40 per aircraft"""
        if HISTORY_DAYS <= 0:
            return
        shards = {}
        for h in set(self.hist_past) | set(self.hist_today):
            segs = self.hist_past.get(h, []) + self.hist_today.get(h, [])
            shards.setdefault(h[:2], {})[h] = sorted(segs, key=lambda s: -s[0])[:40]
        os.makedirs(os.path.join(OUT, "history"), exist_ok=True)
        for k, v in shards.items():
            write_json(os.path.join("history", k + ".json"), {"days": HISTORY_DAYS, "aircraft": v})
        self.hist_written = time.time()

    def route_offsets(self):
        """{hex: nm} how far each aircraft is from the line of its filed route (the route
        placed on the map, nasr.py), for flights at least 40 nm from both ends of it (near
        airports, vectors and approaches are normal); flights without a placed route are left out"""
        out = {}
        pos = getattr(self, "positions", {})
        for h, pts in getattr(self, "route_hex", {}).items():
            p = pos.get(h)
            if not p or p[2] or len(pts) < 2:
                continue
            lat, lon = p[0], p[1]
            k = math.cos(math.radians(lat))
            xy = [((q[2] - lon) * 60 * k, (q[1] - lat) * 60) for q in pts]   # nm, flat around the aircraft
            if math.hypot(*xy[0]) < 40 or math.hypot(*xy[-1]) < 40:
                out[h] = 0
                continue
            best = 1e9
            for (ax, ay), (bx, by) in zip(xy, xy[1:]):
                dx, dy = bx - ax, by - ay
                l2 = dx * dx + dy * dy
                t = max(0.0, min(1.0, -(ax * dx + ay * dy) / l2)) if l2 else 0.0
                best = min(best, math.hypot(ax + t * dx, ay + t * dy))
            out[h] = round(best)
        return out

    def write_routes(self):
        """routes/<xx>.json: the FAA's filed route and next fixes for each aircraft, by the
        first two hex digits; only the files that changed are written"""
        shards = {}
        nasr_ = getattr(self, "nasr", None)
        cache, used, route_hex = getattr(self, "route_pts", {}), {}, {}
        for h, v in self.swim.routes().items():
            if nasr_ and v[1]:   # the route as points on the map, from the FAA's fixes, airways and procedures
                if v[1] not in cache:
                    try:
                        cache[v[1]] = nasr_.resolve(v[1])
                    except Exception as e:
                        log("route", v[1], "not placed:", e)
                        cache[v[1]] = []
                used[v[1]] = cache[v[1]]
            pts = used.get(v[1], []) if v[1] else []
            tais = v[3] if len(v) > 3 else None
            v = v[:3]
            if len(pts) >= 2 or tais:      # [cs, route, fixes, points on the map, approach control's data]
                v.append(pts if len(pts) >= 2 else [])
            if tais:
                v.append(tais)
            shards.setdefault(h[:2], {})[h] = v
            if len(pts) >= 2:
                route_hex[h] = pts
        self.route_hex = route_hex
        self.route_pts = used if nasr_ and nasr_.points else {}
        os.makedirs(os.path.join(OUT, "routes"), exist_ok=True)
        old = getattr(self, "routes_written", {})
        for k in set(old) - set(shards):   # none left in this group: empty it
            shards[k] = {}
        for k, v in shards.items():
            s = json.dumps(v, sort_keys=True)
            if old.get(k) != s:
                write_json(os.path.join("routes", k + ".json"), {"aircraft": v})
                old[k] = s
        self.routes_written = old

    def start_swim(self):
        """FAA SWIM flight plans and arrivals/departures (swim.py), when SWIM_* is set"""
        try:
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            import swim
        except ImportError:
            return
        feeds = swim.configured()
        if not feeds:
            return
        try:
            import solace.messaging  # noqa: F401
        except ImportError:
            log("SWIM is set up but the Solace client is not installed: run extras/install.sh again")
            return
        airports = swim.load_airports(HTML)
        if not airports:
            log("SWIM: no aero.bin in", HTML, "- arrivals and departures need the airport list")
        if self.rx is None:
            self.read_receiver()
        self.swim = swim.Swim(airports, lambda: self.rx, log, os.path.join(STATE, "swim-samples"), self.diverted)
        n = self.swim.load(os.path.join(STATE, "swim.json"))
        if n:
            log(f"SWIM: {n} flight plans kept from before the restart")
        self.swim.start()
        log("SWIM:", ", ".join(feeds))
        try:   # the FAA's fixes, airways and procedures, to draw filed routes (nasr.py)
            import nasr
            self.nasr = nasr.Nasr(os.path.join(STATE, "nasr"), airports, log, USER_AGENT)
            threading.Thread(target=self.nasr.run, daemon=True).start()
        except Exception as e:
            log("FAA route data:", e)

    # state: range per day, the day's counts, type history, aircraft seen before
    def load_state(self):
        self.range_days = {}                   # day -> [band][bin] = [dist, lat, lon] or None
        self.day = today()
        self.day_hex = {}                      # hex -> {"type", "flight", "reg"}
        self.interesting = []                  # dicts, newest last
        self.interesting_keys = set()
        self.type_days = {}                    # day -> {type: count}
        self.known = set()
        self.known_since = today()
        self.types_ever = set()                # every type seen here
        self.lt = {}                           # hex -> loiter samples [(t, lat, lon, alt)], a minute apart
        self.loiter_aps = None
        try:
            with open(os.path.join(STATE, "state.json")) as f:
                st = json.load(f)
            self.range_days = st.get("range", {})
            self.type_days = st.get("type_days", {})
            self.known_since = st.get("known_since", self.known_since)
            self.types_ever = set(st.get("types_ever", []))
            for d in self.type_days.values():
                self.types_ever |= set(d)
            if st.get("day") == self.day:
                self.day_hex = st.get("day_hex", {})
                self.interesting = st.get("interesting", [])
                self.interesting_keys = {(e["hex"], tuple(e["why"])) for e in self.interesting}
                self.types_ever |= {i.get("type") for i in self.day_hex.values() if i.get("type")}
        except FileNotFoundError:
            pass
        except Exception as e:
            log("state not read:", e)
        try:
            with open(os.path.join(STATE, "known.txt")) as f:
                self.known = {line.strip() for line in f if line.strip()}
        except FileNotFoundError:
            pass

    def save_state(self):
        os.makedirs(STATE, exist_ok=True)
        if getattr(self, "swim", None):
            try:
                self.swim.save(os.path.join(STATE, "swim.json"))
            except Exception as e:
                log("SWIM state not saved:", e)
        if hasattr(self, "hist_today"):
            try:
                self.save_history()
            except Exception as e:
                log("history not saved:", e)
        try:
            self.write_log()
        except Exception as e:
            log("flight log not saved:", e)
        st = {"day": self.day, "day_hex": self.day_hex, "interesting": self.interesting[-200:],
              "range": self.range_days, "type_days": self.type_days, "known_since": self.known_since,
              "types_ever": sorted(self.types_ever)}
        tmp = os.path.join(STATE, "state.json.tmp")
        with open(tmp, "w") as f:
            json.dump(st, f, separators=(",", ":"))
        os.replace(tmp, os.path.join(STATE, "state.json"))
        tmp = os.path.join(STATE, "known.txt.tmp")
        with open(tmp, "w") as f:
            f.write("\n".join(sorted(self.known)))
        os.replace(tmp, os.path.join(STATE, "known.txt"))

    def read_receiver(self):
        try:
            with open(RECEIVER) as f:
                r = json.load(f)
            if r.get("lat") is not None and r.get("lon") is not None:
                self.rx = (float(r["lat"]), float(r["lon"]))
        except Exception as e:
            log("receiver.json:", e)
        self.rx_read = time.time()

    def roll_day(self):
        d = today()
        if d == self.day:
            return
        try:
            self.save_history(self.day)
        except Exception as e:
            log("history not saved:", e)
        for h, segs in self.hist_today.items():
            self.hist_past.setdefault(h, []).extend(segs)
        self.hist_today = {}
        cut = time.time() - HISTORY_DAYS * 86400
        for h in list(self.hist_past):
            self.hist_past[h] = [x for x in self.hist_past[h] if x[1] >= cut]
            if not self.hist_past[h]:
                del self.hist_past[h]
        self.type_days[self.day] = self.type_counts()
        self.day = d
        self.day_hex, self.interesting, self.interesting_keys = {}, [], set()
        days = sorted(self.type_days)
        for old in days[:-30]:
            del self.type_days[old]
        for old in sorted(self.range_days)[:-RANGE_DAYS]:
            del self.range_days[old]

    def type_counts(self):
        c = {}
        for v in self.day_hex.values():
            if v.get("type"):
                c[v["type"]] = c.get(v["type"], 0) + 1
        return c

    def rare(self, typ):
        """seen on at most two other occasions (aircraft-days) in the last 30 days"""
        if not typ or len(self.type_days) < 3:
            return False
        return sum(d.get(typ, 0) for d in self.type_days.values()) <= 2

    def flag(self, hexid, info, why, t):
        if why and self.book:
            self.book.mark(hexid, why, t)
        key = (hexid, tuple(why))
        if not why or key in self.interesting_keys:
            return
        self.interesting_keys.add(key)
        self.interesting.append({"hex": hexid, "flight": info.get("flight", ""), "reg": info.get("reg", ""),
                                 "type": info.get("type", ""), "t": round(t), "why": why})

    def diverted(self, f, old, new):
        """a flight the FAA gave a new destination in the air: Seen today, and an alert"""
        cs = f["cs"]
        hexid = f.get("hex") or getattr(self, "by_flight", {}).get(cs, "")
        info = self.day_hex.get(hexid) if hexid else None
        info = dict(info or {}, flight=cs)
        info["type"] = info.get("type") or f.get("type", "")
        self.flag(hexid or cs.lower(), info, ["diverting"], time.time())
        if ALERT_DIVERT:
            text = f"{cs} diverting to {new} (was {old})"
            if f.get("from"):
                text += f", from {f['from']}"
            if info.get("type"):
                text += f", {info['type']}"
            send_alert(f"wasm1090: {cs} diverting", text, hexid)

    def update(self, data):
        now = float(data.get("now") or time.time())
        self.roll_day()
        first_ok = (time.time() - time.mktime(time.strptime(self.known_since, "%Y-%m-%d"))) > 2 * 86400
        live = set()
        by_flight = {}
        self.positions = {}   # hex -> (lat, lon, on the ground): for the off-route check
        for a in data.get("aircraft", []):
            hexid = a.get("hex", "")
            if not hexid:
                continue
            if a.get("lat") is not None and a.get("lon") is not None:
                self.positions[hexid] = (a["lat"], a["lon"], a.get("alt_baro") == "ground")
            flight = (a.get("flight") or "").strip()
            if flight.strip("0") == "" or flight.strip("@") == "":
                flight = ""   # a blank transponder callsign
            if flight:
                by_flight[flight] = hexid
            info = self.day_hex.get(hexid)
            if info is None:
                reg, typ, flags, desc = self.db.lookup(hexid)
                info = {"type": typ, "reg": reg, "flight": flight, "flags": flags, "desc": desc}
                self.day_hex[hexid] = info
                why = []
                if flags[:1] == "1":
                    why.append("military")
                if flags[1:2] == "1":
                    why.append("interesting")
                if flags[2:3] == "1":
                    why.append("pia")
                if desc[:1] == "H":
                    why.append("helicopter")
                if self.rare(typ):
                    why.append("rare")
                if typ and typ not in self.types_ever:
                    if first_ok:
                        why.append("new type")
                    self.types_ever.add(typ)
                if first_ok and hexid not in self.known and not hexid.startswith("~"):
                    why.append("first")
                self.known.add(hexid)
                self.flag(hexid, info, why, now)
                self.special_alert(a, hexid, info, why)
            elif flight and not info.get("flight"):
                info["flight"] = flight
            alt = a.get("alt_baro")
            alt_ft = 0 if alt == "ground" else alt if isinstance(alt, (int, float)) else None
            if min(a.get("seen", 99), a.get("seen_pos", 99)) < 30:
                self.hist_note(hexid, flight, now)
                if self.book:
                    self.book.note(a, flight, now)
            if self.goarounds and not light(a, info):
                self.goarounds.update(a, now)   # not light aircraft: their practice approaches are not go-arounds
            gs = a.get("gs")
            dyn = []
            if info.get("flight", "").strip("0") == "":
                info["flight"] = flight   # replace a blank transponder callsign kept from before
            known = bool(info.get("type") or info.get("flight"))   # junk decodes have neither
            if known and alt_ft is not None and alt_ft >= 50000:
                dyn.append("high")
            if known and isinstance(gs, (int, float)) and gs >= 650:
                dyn.append("fast")
            self.flag(hexid, info, dyn, now)
            lat, lon = a.get("lat"), a.get("lon")
            if lat is None or lon is None or a.get("seen_pos", 99) > 2:
                continue
            live.add(hexid)
            if alt_ft and self.loiter_sample(hexid, now, lat, lon, alt_ft):
                self.flag(hexid, info, ["loitering"], now)
                self.special_alert(a, hexid, info, ["loitering"])
            if self.rx and alt_ft is not None:
                d = dist_nm(self.rx[0], self.rx[1], lat, lon)
                if 1 < d < 450:
                    b = 0 if alt_ft < BANDS[0][0] else 1 if alt_ft < BANDS[1][0] else 2
                    k = int(bearing(self.rx[0], self.rx[1], lat, lon) / 2) % BINS
                    day = self.range_days.setdefault(self.day, [[None] * BINS for _ in BANDS])
                    cur = day[b][k]
                    if cur is None or d > cur[0]:
                        day[b][k] = [round(d, 2), round(lat, 4), round(lon, 4)]
                        self.dirty_range = True
            if ALERT_EMERGENCY or ALERT_WATCH:
                self.check_alert(a, hexid, info, flight)
        self.live = live
        if int(now) % 60 == 0:
            for h in [h for h, s in self.lt.items() if now - s[-1][0] > 600]:
                del self.lt[h]
        self.by_flight = by_flight
        self.data = data

    def special_alert(self, a, hexid, info, why):
        """an alert for a notable aircraft: a reason in ALERT_SPECIAL, or a type in ALERT_TYPES"""
        typ = (info.get("type") or "").upper()
        reasons = [w for w in why if w in ALERT_SPECIAL]
        if typ and typ in ALERT_TYPES:
            reasons.append("on the type list")
        if not reasons:
            return
        key = (hexid, "special", reasons[0])
        if time.time() - self.alerted.get(key, 0) < 20 * 3600:
            return   # once a day for each aircraft and reason
        self.alerted[key] = time.time()
        flight = (a.get("flight") or "").strip() or info.get("flight", "")
        name = flight or info.get("reg") or hexid
        parts = [f"{name} ({', '.join(reasons)}) in range"]
        if typ:
            parts.append(typ + (f" {info['reg']}" if info.get("reg") and info.get("reg") != name else ""))
        if isinstance(a.get("alt_baro"), (int, float)):
            parts.append(f"{a['alt_baro']:,} ft")
        if self.rx and a.get("lat") is not None:
            d = dist_nm(self.rx[0], self.rx[1], a["lat"], a["lon"])
            parts.append(f"{d:.0f} nm from the receiver at {bearing(self.rx[0], self.rx[1], a['lat'], a['lon']):.0f}\u00b0")
        send_alert(f"wasm1090: {name} {reasons[0]}", ", ".join(parts), hexid.lstrip("~"))

    def loiter_sample(self, hexid, t, lat, lon, alt):
        """note a position a minute; True once when the aircraft has loitered for 30 minutes:
        within 10 nm of one point, 30 nm or more flown, within 1,500 ft of one altitude, and
        not within 3 nm of a runway of 2,000 ft or more (as the page, aircraft.h)"""
        s = self.lt.setdefault(hexid, [])
        if s and t - s[-1][0] < 60:
            return False
        if s and t - s[-1][0] > 180:
            s.clear()
        s.append((t, lat, lon, alt))
        del s[:-46]
        if len(s) < 31 or getattr(self, "loitered", {}).get(hexid, 0) > t - 3 * 3600:
            return False
        w = s[-31:]
        if max(p[3] for p in w) - min(p[3] for p in w) > 1500:
            return False
        clat, clon = sum(p[1] for p in w) / len(w), sum(p[2] for p in w) / len(w)
        if any(dist_nm(clat, clon, p[1], p[2]) > 10 for p in w):
            return False
        if sum(dist_nm(w[i][1], w[i][2], w[i + 1][1], w[i + 1][2]) for i in range(len(w) - 1)) < 30:
            return False
        if self.loiter_aps is None:
            try:
                sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
                import approach
                self.loiter_aps = [(la, lo) for _, la, lo, _ in approach.long_runways(HTML, 2000)]
            except Exception as e:
                log("airports for loitering not read:", e)
                self.loiter_aps = []
        if any(abs(la - clat) < 0.06 and dist_nm(clat, clon, la, lo) < 3 for la, lo in self.loiter_aps):
            return False
        if not hasattr(self, "loitered"):
            self.loitered = {}
        self.loitered[hexid] = t
        return True

    def check_alert(self, a, hexid, info, flight):
        sq = a.get("squawk", "")
        em = a.get("emergency", "none")
        reason = None
        if ALERT_EMERGENCY and (sq in EMERGENCY_SQUAWKS or (em and em != "none")):
            reason = f"squawking {sq} ({EMERGENCY_SQUAWKS[sq]})" if sq in EMERGENCY_SQUAWKS else f"emergency: {em}"
        elif ALERT_WATCH:
            ids = {hexid.upper(), flight.upper(), info.get("reg", "").upper()} - {""}
            if ids & set(ALERT_WATCH):
                reason = "on the watch list is in range"
        if not reason:
            return
        t = time.time()
        if t - self.alerted.get(hexid, 0) < ALERT_COOLDOWN:
            return
        self.alerted[hexid] = t
        name = flight or info.get("reg") or hexid
        parts = [f"{name} {reason}"]
        if info.get("type"):
            parts.append(info["type"])
        if isinstance(a.get("alt_baro"), (int, float)):
            parts.append(f"{a['alt_baro']:,} ft")
        if self.rx and a.get("lat") is not None:
            d = dist_nm(self.rx[0], self.rx[1], a["lat"], a["lon"])
            parts.append(f"{d:.0f} nm from the receiver at {bearing(self.rx[0], self.rx[1], a['lat'], a['lon']):.0f}\u00b0")
        text = ", ".join(parts)
        if reason.startswith(("squawking", "emergency")):
            text += self.emergency_help(a, flight)
        send_alert(f"wasm1090: {name}", text, hexid.lstrip("~"))

    def emergency_help(self, a, flight):
        """for an emergency alert: the nearest airports it could use, and its FAA flight plan"""
        out = ""
        try:
            if a.get("lat") is not None:
                sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
                import approach
                if getattr(self, "long_rwys", None) is None:
                    self.long_rwys = approach.long_runways(HTML)
                large = (a.get("category") or "") in ("A3", "A4", "A5")
                near = approach.nearest(self.long_rwys, a["lat"], a["lon"], 5000 if large else 3000) if self.long_rwys else []
                if near:
                    out += ". Nearest: " + "; ".join(f"{i} {d:.0f} nm at {b:.0f}\u00b0 ({ft:,} ft)" for i, d, b, ft in near)
            f = self.swim.flights.get(flight) if self.swim and flight else None
            if f and (f.get("from") or f.get("to")):
                out += f". Filed with the FAA: {f.get('from') or '?'} - {f.get('to') or '?'}"
        except Exception as e:
            log("emergency details:", e)
        return out

    def write_range(self):
        best = [[None] * BINS for _ in BANDS]
        for day in self.range_days.values():
            for b in range(len(BANDS)):
                for k in range(BINS):
                    v = day[b][k]
                    if v and (best[b][k] is None or v[0] > best[b][k][0]):
                        best[b][k] = v
        write_json("range.json", {"days": len(self.range_days), "bins": BINS,
                                  "bands": [{"name": BANDS[b][1], "points": [[v[1], v[2]] if v else None for v in best[b]]}
                                            for b in range(len(BANDS))]})
        self.dirty_range = False

    def write_seen(self):
        types = sorted(self.type_counts().items(), key=lambda kv: -kv[1])[:10]
        ops = {}
        for v in self.day_hex.values():
            f = v.get("flight", "")
            if len(f) >= 4 and f[:3].isalpha() and f[:3].isupper() and f[3].isdigit():
                ops[f[:3]] = ops.get(f[:3], 0) + 1
        live = getattr(self, "live", set())
        out = []
        for e in reversed(self.interesting[-40:]):
            out.append(dict(e, live=e["hex"] in live))
        write_json("seen.json", {"day": self.day, "aircraft": len(self.day_hex), "types": [list(t) for t in types],
                                 "operators": [list(o) for o in sorted(ops.items(), key=lambda kv: -kv[1])[:10]],
                                 "interesting": out})

    def compare(self):
        if not COMPARE_URL or not self.rx:
            return
        url = COMPARE_URL.replace("{lat}", f"{self.rx[0]:.4f}").replace("{lon}", f"{self.rx[1]:.4f}").replace("{nm}", str(int(COMPARE_RADIUS)))
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": USER_AGENT, "Accept": "application/json"}), timeout=15) as r:
                agg = json.load(r)
        except Exception as e:
            log("compare:", e)
            return
        theirs = {}
        for a in agg.get("ac") or agg.get("aircraft") or []:
            h = (a.get("hex") or "").lower()
            if not h or a.get("lat") is None or a.get("lon") is None:
                continue
            if dist_nm(self.rx[0], self.rx[1], a["lat"], a["lon"]) <= COMPARE_RADIUS:
                theirs[h] = a
        mine = set()
        for a in getattr(self, "data", {}).get("aircraft", []):
            if a.get("lat") is None or a.get("seen_pos", 99) > 60:
                continue
            if dist_nm(self.rx[0], self.rx[1], a["lat"], a["lon"]) <= COMPARE_RADIUS:
                mine.add(a.get("hex", "").lower().lstrip("~"))
        missing = []
        for h, a in theirs.items():
            if h in mine:
                continue
            alt = a.get("alt_baro")
            missing.append([h, (a.get("flight") or "").strip(), round(a["lat"], 4), round(a["lon"], 4),
                            0 if alt == "ground" else alt if isinstance(alt, (int, float)) else None,
                            a.get("track"), a.get("gs")])
        write_json("compare.json", {"source": COMPARE_NAME, "t": round(time.time(), 1), "radius_nm": COMPARE_RADIUS,
                                    "aggregator": len(theirs), "here": len(set(theirs) & mine),
                                    "only_here": len(mine - set(theirs)), "missing": missing[:600]})

    def run(self, once=False):
        last_seen = last_state = last_range = last_swim = last_surface = last_log = 0
        while True:
            t = time.time()
            if t - self.rx_read > 600:
                self.read_receiver()
            try:
                mt = os.stat(AIRCRAFT).st_mtime
                if mt != self.last_mtime:
                    self.last_mtime = mt
                    with open(AIRCRAFT) as f:
                        self.update(json.load(f))
            except (FileNotFoundError, json.JSONDecodeError):
                pass
            except Exception as e:
                log("update:", e)
            if t - last_seen >= 30 or once:
                last_seen = t
                self.write_seen()
            if (self.dirty_range and t - last_range >= 60) or once:
                last_range = t
                self.write_range()
            if self.swim and (t - last_surface >= 3 or once):   # surface surveillance: every few seconds
                last_surface = t
                try:
                    write_json("surface.json", self.swim.surface_snapshot())
                except Exception as e:
                    log("surface.json:", e)
                try:
                    write_json("tracks.json", self.swim.tracks_snapshot())
                except Exception as e:
                    log("tracks.json:", e)
            if self.swim and (t - last_swim >= 30 or once):
                last_swim = t
                try:
                    write_json("metering.json", self.swim.meter_snapshot())
                except Exception as e:
                    log("metering.json:", e)
                try:
                    write_json("nas.json", self.swim.nas_snapshot())
                except Exception as e:
                    log("nas.json:", e)
                try:
                    snap = self.swim.snapshot()
                    self.ap_rows = snap["airports"]
                    off = self.route_offsets()
                    for row in snap["flights"]:   # nm from the filed route's line, -1 when not known
                        row.append(off.get(row[1], -1) if row[1] else -1)
                    write_json("flights.json", snap)
                except Exception as e:
                    log("flights.json:", e)
                try:
                    self.write_routes()
                except Exception as e:
                    log("routes:", e)
            if HISTORY_DAYS > 0 and (t - self.hist_written >= 600 or once):
                try:
                    self.write_history()
                except Exception as e:
                    log("history:", e)
            if self.book and (t - last_log >= 60 or once):
                last_log = t
                try:
                    self.write_log()
                except Exception as e:
                    log("flight log:", e)
            if COMPARE_URL and t - self.compare_at >= COMPARE_INTERVAL:
                self.compare_at = t
                threading.Thread(target=self.compare, daemon=True).start()
            if t - last_state >= 300:
                last_state = t
                try:
                    self.save_state()
                except Exception as e:
                    log("state not saved:", e)
            if once:
                return
            time.sleep(1)


def main():
    if "--test-alert" in sys.argv:
        send_alert("wasm1090: test alert", "This is a test of the wasm1090-extras alerts.")
        time.sleep(20)
        return
    x = Extras()
    def stop(*_):
        try:
            x.save_state()
        finally:
            sys.exit(0)
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    log(f"wasm1090-extras: reading {AIRCRAFT}, writing {OUT}"
        + (f", comparing with {COMPARE_NAME}" if COMPARE_URL else "")
        + (", alerts on" if (ALERT_NTFY or ALERT_WEBHOOK or (ALERT_EMAIL_TO and SMTP_HOST)) else ""))
    x.run(once="--once" in sys.argv)
    if "--once" in sys.argv:
        x.save_state()


if __name__ == "__main__":
    main()
