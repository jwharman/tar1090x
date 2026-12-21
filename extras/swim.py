"""FAA SWIM (SCDS) bridge for wasm1090-extras: flight plans and reported
arrivals and departures around the receiver, written to flights.json.

Feeds, each optional, configured in /etc/default/wasm1090-extras as
SWIM_<FEED>_URL, _VPN, _USER, _QUEUE and _PASSWORD:

  FDPS   SFDPS Flight FIXM: flight plans (callsign, aircraft type and
         address, origin, destination) with actual departure and arrival times,
         and diversions (a flight in the air given a new destination airport, from the same
         origin; the next leg under the same callsign, such as the return from an out-and-back
         from a hub, is a new flight, not a diversion)
  STDDS  SMES surface movement events (landings and take-offs with the
         runway, at airports with surface radar), TDES tower departure
         events (departure clearances: the aircraft, its gate, departure
         procedure and destination) and the digital ATIS, and APDS runway
         visual range, ASDE-X surface positions (surface.json), and TAIS
         approach control tracks with their flight data (tracks.json)
  TFMS   flight times, delay programs, runway configurations, and the
         TFMS position reports for flights near the receiver (tracks.json)
  TBFM   Time-Based Flow Management: the metering times (ETA and STA at the
         meter fix and the runway), meter fix and runway of flights to and
         from airports near the receiver, and those airports' metering rates
         and configuration (metering.json)
  TFDM   Terminal Flight Data Manager: connected and its messages counted,
         with examples kept in the samples folder; not read yet

What it holds is saved to a file every few minutes (save, load), so a restart
keeps the flight plans and the board does not start empty.

Needs the Solace Python client (pip install solace-pubsubplus), which
extras/install.sh puts in /opt/wasm1090-extras-venv. Each feed runs in its
own thread and reconnects after an error.
"""

import json
import math
import os
import re
import threading
import time
import xml.etree.ElementTree as ET
from calendar import timegm

import nas
from nas import NasMixin

import glob
import struct

FEEDS = ("FDPS", "STDDS", "TFMS", "TFDM", "TBFM")
TRACK_KEEP_S = {"tais": 20, "tfms": 150}   # a track not updated for this long is dropped
KEEP_FLIGHT_S = 3 * 3600      # a flight plan not updated for this long is dropped
KEEP_EVENT_S = 2 * 3600
AHEAD_S = 600                 # an "actual" time later than this from now is not one (FDPS has sent one 10 h ahead)
DIVERT_BACK_S = 600           # a diverted flight goes back to its first destination only when that is all the FAA names for this long
NEAR_NM = 330                 # airports and aircraft this close to the receiver are kept


def load_airports(html):
    """{ident: (lat, lon)} from the plotter's aero.bin (wasm/pack-aero.js, AER2)"""
    files = sorted(glob.glob(os.path.join(html, "aero_*.bin")) + glob.glob(os.path.join(html, "aero.bin")), key=os.path.getmtime)
    if not files:
        return {}
    with open(files[-1], "rb") as f:
        b = f.read()
    if b[:4] != b"AER2":
        return {}
    n_as, n_rw, n_ap = struct.unpack_from("<III", b, 4)
    o = 16
    for _ in range(n_as):   # class, name, floor, ceiling, rings of points
        o += 1
        o += 1 + b[o]
        o += 4
        (rings,) = struct.unpack_from("<H", b, o); o += 2
        for _ in range(rings):
            (n,) = struct.unpack_from("<H", b, o); o += 2 + n * 8
    o += n_rw * 31
    aps = {}
    for _ in range(n_ap):
        lat, lon = struct.unpack_from("<ii", b, o); o += 10
        n = b[o]; ident = b[o + 1:o + 1 + n].decode("latin1"); o += 1 + n
        o += 1 + b[o]
        aps[ident] = (lat / 1e5, lon / 1e5)
    return aps


def feed_settings(name):
    env = lambda k: os.environ.get(f"SWIM_{name}_{k}", "").strip()
    s = {k: env(k) for k in ("URL", "VPN", "USER", "QUEUE", "PASSWORD")}
    return s if all(s.values()) else None


def configured():
    return [f for f in FEEDS if feed_settings(f)]


def iso_t(s):
    """'2026-12-19T05:34:00Z' or with milliseconds -> unix seconds"""
    if not s:
        return 0
    m = re.match(r"(\d{4})-(\d\d)-(\d\d)T(\d\d):(\d\d):(\d\d)(\.\d+)?", s)
    if not m:
        return 0
    y, mo, d, h, mi, se = (int(v) for v in m.groups()[:6])
    return timegm((y, mo, d, h, mi, se)) + (float(m.group(7)) if m.group(7) else 0)


def bearing(lat1, lon1, lat2, lon2):
    """initial great-circle bearing, degrees true"""
    p1, p2, dl = math.radians(lat1), math.radians(lat2), math.radians(lon2 - lon1)
    y = math.sin(dl) * math.cos(p2)
    x = math.cos(p1) * math.sin(p2) - math.sin(p1) * math.cos(p2) * math.cos(dl)
    return math.degrees(math.atan2(y, x)) % 360


class Props:
    """a received message's properties, read one at a time: the Solace library reads them all into a
    dict in Python for any one of them, which was a sixth of the service's CPU. get() asks the C
    library for that one property; anything else (items(), repr(), a property that is not a string,
    or a library without what this uses) reads them all, as before."""
    fast = True   # turned off for good when a check against the full read disagrees
    __slots__ = ("m", "all", "got")

    def __init__(self, m):
        self.m, self.all, self.got = m, None, {}

    def full(self):
        if self.all is None:
            self.all = self.m.get_properties() or {}
        return self.all

    def one(self, name):
        """the property as the C library gives it; KeyError when it cannot say"""
        import ctypes
        import solace
        from solace.messaging.config._sol_constants import SOLCLIENT_OK as OK, SOLCLIENT_NOT_FOUND as NOT_FOUND
        lib, sm = solace.CORE_LIB, self.m._solace_message
        map_p, val = ctypes.c_void_p(None), ctypes.c_char_p()
        rc = sm.get_user_property_map(map_p)
        if rc == NOT_FOUND:    # no properties at all
            return None
        if rc != OK:
            raise KeyError(name)
        try:
            rc = lib.solClient_container_getStringPtr(map_p, ctypes.byref(val), name.encode())
        finally:
            lib.solClient_container_closeMapStream(ctypes.byref(map_p))
        if rc == OK:
            return val.value.decode("utf-8", "replace")
        if rc == NOT_FOUND:    # not in the map
            return None
        raise KeyError(name)   # there, but not a string: the full read says what it is

    def get(self, name, default=None):
        if self.all is not None or not Props.fast:
            return self.full().get(name, default)
        if name not in self.got:
            try:
                self.got[name] = self.one(name)
            except Exception:
                return self.full().get(name, default)
        v = self.got[name]
        return default if v is None else v

    def check(self, names):
        """does the one-at-a-time read agree with the full one for these? (the first messages of each feed)"""
        full = self.full()
        for n in names:
            try:
                v = self.one(n)
            except Exception:
                continue
            if v != (str(full[n]) if n in full else None):
                return f"{n}: {v!r} read alone, {full.get(n)!r} in the full read"
        return ""

    def items(self):
        return self.full().items()

    def __repr__(self):
        return repr(self.full())


def local(tag):
    return tag.rsplit("}", 1)[-1]


def find(el, *path):
    """the first descendant along the local tag names in path (namespaces ignored)"""
    for name in path:
        nxt = None
        for c in el.iter():
            if c is not el and local(c.tag) == name:
                nxt = c
                break
        if nxt is None:
            return None
        el = nxt
    return el


def child(el, name):
    for c in el:
        if local(c.tag) == name:
            return c
    return None


def text(el, name):
    c = find(el, name) if el is not None else None
    return (c.text or "").strip() if c is not None and c.text else ""


class Swim(NasMixin):
    def __init__(self, airports, rx, log, samples="", on_divert=None):
        """airports: {ident: (lat, lon)}; rx: a callable giving (lat, lon) or None;
        samples: a folder to keep the first few messages of kinds not seen in
        testing (tower departure events, surface events other than on/runway)"""
        self.airports, self.rx, self.log, self.samples = airports, rx, log, samples
        self.saved = {}
        self.on_divert = on_divert   # called with the flight's dict, its old and new destination
        self.atis = {}        # airport -> {"code", "t", "text"}
        self.rvr = {}         # airport -> ({runway: feet}, time)
        self.cleared = {}     # (airport, callsign) -> {"t", "type", "to", "gate", "sid"}: cleared to depart
        self.lock = threading.Lock()
        self.flights = {}     # callsign -> dict
        self.events = {}      # (airport, kind, callsign) -> dict
        self.counts = {}
        self.connected = {}
        self.near_cache = {}   # airport -> within NEAR_NM
        self.tracon_near = {}  # approach control -> near the receiver (TAIS)
        self.tais_ac = {}      # hex -> what the approach control has on it (TAIS)
        self.tais_tracks = {}  # (approach control, track number) -> the radar track (TAIS), for tracks.json
        self.tfms_tracks = {}  # callsign -> the latest TFMS position report near the receiver, for tracks.json
        self.kinds = {}        # feed -> message kind -> count, for the feeds only sampled (TFDM, TBFM)
        self.stats_logged = {}
        self.fdps_kept = [0, 0]  # FDPS: messages of the collections parsed that were kept, of all in them
        self.skipped = {}      # messages passed over as not about the receiver's area, by feed
        self.surface = {}     # airport -> ASDE-X track number -> what surface surveillance has on it (asdex)
        self.stdds_kinds = {}  # STDDS message kinds not read, counted
        self.aptc = {}        # airport -> {"arr", "dep", "aar", "adr", "wx", "t"}: runways in use and rates (TFMS)
        self.programs = {}    # (airport, "S" | "G") -> ground stop or delay program (TFMS)
        self.meter = {}       # (gufi, destination) -> a flight TBFM is scheduling: meter fix, runway, ETAs and STAs
        self.meter_ap = {}    # airport -> its TBFM rates, configuration and which centres meter to it
        self.nas_init()       # TFDM, TFMS flow, SFDPS airspace and status, hold bars (nas.py)

    # ---- what is kept -----------------------------------------------------------------------
    def near(self, lat, lon):
        rx = self.rx()
        if not rx or lat is None:
            return False
        # most positions in a nationwide feed are far: a box first, the great circle only inside it
        if abs(lat - rx[0]) > NEAR_NM / 60 + 0.1 or abs((lon - rx[1] + 180) % 360 - 180) * max(0.2, math.cos(math.radians(rx[0]) + 0.1)) > NEAR_NM / 60 + 0.1:
            return False
        p1, p2 = math.radians(rx[0]), math.radians(lat)
        a = math.sin((p2 - p1) / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(math.radians(lon - rx[1]) / 2) ** 2
        return 3440.065 * 2 * math.asin(min(1, math.sqrt(a))) <= NEAR_NM

    def near_airport(self, ident):
        rx = self.rx()
        c = self.near_cache
        if c.get(None) != rx:      # the receiver moved (or is known now): look again
            c.clear()
            c[None] = rx
        if ident not in c:
            ap = self.airports.get(ident)
            c[ident] = bool(ap) and self.near(ap[0], ap[1])
        return c[ident]

    def add_event(self, ap, kind, cs, hexid, typ, rwy, t, other, src):
        if not cs or not t or t - time.time() > AHEAD_S or not self.near_airport(ap):
            return   # a take-off or landing in the future has not happened
        key = (ap, kind, cs)
        with self.lock:
            e = self.events.get(key)
            if e and abs(e["t"] - t) < 1800:
                # a runway report beats a flight-plan time; keep the first take-off and the landing
                if rwy and not e["rwy"]:
                    e["rwy"] = rwy
                if src in ("SMES", "TDES") and e["src"] in ("FDPS", "TFMS"):
                    e["t"], e["src"] = t, src
                e["hex"] = e["hex"] or hexid
                e["type"] = e["type"] or typ
                return
            self.events[key] = {"ap": ap, "kind": kind, "cs": cs, "hex": hexid, "type": typ, "rwy": rwy,
                                "t": t, "other": other, "src": src}

    def new_leg(self, f, gufi, dep_ap, arr_ap, dep_rpt, now):
        """is this message about a later flight under the same callsign than the one f holds?"""
        if gufi and f.get("gufi") and gufi != f["gufi"]:
            return True                                    # the FAA's own id for the flight differs
        if dep_ap and f["from"] and dep_ap != f["from"]:
            return True                                    # leaving from somewhere else: the next leg
        if f["arr_act"] or (f["arr_t"] and now - f["arr_t"] > 1800 and f["dep_act"]):
            return True                                    # the last one landed (or should have, 30 min ago)
        if dep_rpt is not None and f["dep_act"]:
            act = find(dep_rpt, "runwayTime", "actual")
            t = iso_t(act.get("time")) if act is not None and act.get("time") else 0
            if t and abs(t - f["dep_t"]) > 1800:
                return True                                # a different takeoff
        return False

    def keep_sample(self, kind, body):
        """the first five messages of a kind, kept in the samples folder; body may be a function
        giving the text, made only when it is kept"""
        if not self.samples or self.saved.get(kind, 0) >= 5:
            return
        if callable(body):
            body = body()
        self.saved[kind] = self.saved.get(kind, 0) + 1
        try:
            os.makedirs(self.samples, exist_ok=True)
            with open(os.path.join(self.samples, f"{kind}_{self.saved[kind]}.xml"), "w") as f:
                f.write(body)
        except OSError:
            pass

    # ---- SFDPS Flight FIXM -------------------------------------------------------------------
    def fdps(self, body, props):
        dt = props.get("FDPS_DataType", "FlightFIXM")
        if dt != "FlightFIXM" or "<flight" not in body:
            if dt in ("AirspaceAIXM", "ERGMP", "STATUS"):
                return self.fdps_other(dt, body, props)   # airspace, host and feed status (nas.py)
            self.keep_sample("fdps_" + (dt or "none")[:30], "<!-- " + repr(props)[:800].replace("--", "- -") + " -->\n" + body)
            return
        if not self.fdps_concerns(body):
            self.skipped["FDPS"] = self.skipped.get("FDPS", 0) + 1
            return
        body = self.fdps_trim(body)
        root = ET.fromstring(body)
        msgs = [m for m in root.iter() if local(m.tag) == "flight"]
        now = time.time()
        for fl in msgs:
            ident = find(fl, "flightIdentification")
            cs = (ident.get("aircraftIdentification") or "").strip() if ident is not None else ""
            if not cs:
                continue
            dep, arr = child(fl, "departure"), child(fl, "arrival")
            dep_ap = self.ap_id(dep.get("departurePoint", "")) if dep is not None else ""
            arr_ap = self.ap_id(arr.get("arrivalPoint", "")) if arr is not None else ""
            pos = find(fl, "enRoute", "position", "pos")
            lat = lon = None
            if pos is not None and pos.text:
                try:
                    lat, lon = (float(v) for v in pos.text.split()[:2])
                except ValueError:
                    pass
            g = find(fl, "gufi")
            gufi = (g.text or "").strip() if g is not None else ""
            with self.lock:
                f = self.flights.get(cs)
            if f and self.new_leg(f, gufi, dep_ap, arr_ap, child(dep, "runwayPositionAndTime") if dep is not None else None, now):
                f = None   # the next flight under this callsign: start afresh
            relevant = self.near_airport(dep_ap) or self.near_airport(arr_ap) or (lat is not None and self.near(lat, lon)) or f
            if not relevant:
                continue
            f = f or {"cs": cs, "hex": "", "type": "", "from": "", "to": "", "dep_t": 0, "dep_act": 0, "arr_t": 0, "arr_act": 0,
                      "div": "", "div_t": 0}
            if gufi:
                f["gufi"] = gufi
            st = find(fl, "flightStatus")
            status = (st.get("fdpsFlightStatus") or "") if st is not None else ""
            if status:
                f["status"] = status
            # a diversion: the destination of a flight in the air changes from one airport to another
            to_ap = arr_ap
            if f["div"] and arr_ap == f["to"]:
                f["back_t"] = 0                              # the new destination again
            elif f["dep_act"] and not f["arr_act"] and f["to"] and arr_ap and arr_ap != f["to"] \
                    and dep_ap and dep_ap == f["from"] and arr_ap in self.airports and f["to"] in self.airports:
                if arr_ap == f["div"]:
                    # the first destination again. For a while after a diversion the FAA's messages
                    # name either airport, so it goes back only when the first is all they name
                    f["back_t"] = f.get("back_t") or now
                    if now - f["back_t"] >= DIVERT_BACK_S:
                        f["div"], f["div_t"], f["back_t"] = "", 0, 0
                    else:
                        to_ap = f["to"]
                elif not f["div"]:
                    f["div"], f["div_t"] = f["to"], now
                    self.log(f"SWIM: {cs} diverting to {arr_ap} (was {f['to']})")
                    if self.on_divert:
                        try:
                            self.on_divert(dict(f, to=arr_ap), f["div"], arr_ap)
                        except Exception as e:
                            self.log(f"SWIM: diversion not reported: {e}")
            f["from"] = dep_ap or f["from"]
            f["to"] = to_ap or f["to"]
            for el, k in ((dep, "dep"), (arr, "arr")):
                if el is None:
                    continue
                rt = find(el, "runwayTime")
                if rt is None:
                    continue
                act, est = child(rt, "actual"), child(rt, "estimated")
                if act is not None and act.get("time") and iso_t(act.get("time")) - now <= AHEAD_S:
                    f[k + "_t"], f[k + "_act"] = iso_t(act.get("time")), 1
                elif est is not None and est.get("time") and not f[k + "_act"]:
                    f[k + "_t"] = iso_t(est.get("time"))
            # the filed route ("KBNA.KRSTA4.OLSIE..IIU..HEVAN..BONNT.VEECK5.KORD/2241") and the
            # fixes ahead with the FAA's estimated times (names only: the FAA sends no positions)
            for el in fl.iter():
                tag = local(el.tag)
                if tag == "route" and el.get("nasRouteText"):
                    f["rt"] = el.get("nasRouteText").strip()
                elif tag == "expandedRoute":
                    wp = []
                    for rp in el.iter():
                        if local(rp.tag) != "routePoint":
                            continue
                        pt = child(rp, "point")
                        fix = (pt.get("fix") or "").strip() if pt is not None else ""
                        if fix:
                            wp.append([fix, round(iso_t(rp.get("estimatedTime"))) if rp.get("estimatedTime") else 0])
                    if wp:
                        f["wp"], f["wp_seen"] = wp[:40], now
            ac = find(fl, "aircraftDescription")
            if ac is not None:
                f["hex"] = (ac.get("aircraftAddress") or f["hex"]).lower()
                model = find(ac, "icaoModelIdentifier")
                if model is not None and model.text:
                    f["type"] = model.text.strip()
            f["seen"] = now
            with self.lock:
                self.flights[cs] = f
            if f["dep_act"] and f["dep_t"]:
                self.add_event(f["from"], "D", cs, f["hex"], f["type"], "", f["dep_t"], f["to"], "FDPS")
            if f["arr_act"] and f["arr_t"]:
                self.add_event(f["to"], "A", cs, f["hex"], f["type"], "", f["arr_t"], f["from"], "FDPS")

    # ---- TFMS: flight data (times, estimates) and flow data (programs) ----------------------
    # the FAA's three-letter codes of airports whose ICAO code is not K, C or P and the three letters
    FAA3 = {"SJU": "TJSJ", "BQN": "TJBQ", "PSE": "TJPS", "STT": "TIST", "STX": "TISX", "GUM": "PGUM", "SPN": "PGSN",
            "OGG": "PHOG", "KOA": "PHKO", "LIH": "PHLI", "ITO": "PHTO", "MKK": "PHMK", "LNY": "PHNY",
            "FAI": "PAFA", "JNU": "PAJN", "KTN": "PAKT", "SIT": "PASI", "BET": "PABE", "ADQ": "PADQ", "OME": "PAOM",
            "OTZ": "PAOT", "BRW": "PABR", "SCC": "PASC", "CDV": "PACV", "DLG": "PADL", "AKN": "PAKN", "ENA": "PAEN"}

    def ap_id(self, code):
        """an airport as the plotter names it: the FAA's messages use "SEA" for KSEA, "HNL" for PHNL,
        "YYZ" for CYYZ"""
        code = (code or "").strip()
        if len(code) == 3 and code.isalnum():
            for c in ("K" + code, self.FAA3.get(code, ""), "C" + code if code[0] == "Y" else "", "P" + code):
                if c in self.airports:
                    return c
        return code

    def tfms(self, body, props):
        """TFMS R14: flight messages (fltdMessage) give the FAA's departure and arrival
        estimates, controlled departure times and actual times, also for flights not yet
        in FDPS airspace; flow messages (fiMessage) give ground stops and delay programs
        and airport runway configurations and rates"""
        if "<fdm:fltdMessage" in body or "fltdMessage" in body[:3000]:
            return self.tfms_flights(body)
        m = re.search(r'msgType="([A-Za-z_]+)"', body[:4000])
        kind = m.group(1) if m else ""
        if kind in ("GS", "GDP", "APTC") or kind.endswith("_CNX"):
            return self.tfms_flow(kind, body)
        if kind in self.TFMS_MORE or "tfmsStatusOutput" in body[:3000]:
            return self.tfms_more(kind, body)
        self.keep_sample("tfms_" + (kind or "unknown")[:40], body)

    def tfms_flights(self, body):
        now = time.time()
        # most messages are about flights far away: look at the airports first, without parsing
        if not any(self.near_airport(self.ap_id(a)) for a in re.findall(r'(?:arrArpt|depArpt)="([A-Z0-9]+)"', body)) \
                and not any(cs in self.flights for cs in re.findall(r'acid="([A-Z0-9]+)"', body)) \
                and not self.tfms_near_position(body):
            self.skipped["TFMS"] = self.skipped.get("TFMS", 0) + 1
            return
        root = ET.fromstring(body)
        for fm in root.iter():
            if local(fm.tag) != "fltdMessage":
                continue
            mt = fm.get("msgType", "")
            cs = (fm.get("acid") or "").strip()
            dep_ap, arr_ap = self.ap_id(fm.get("depArpt")), self.ap_id(fm.get("arrArpt"))
            if mt == "trackInformation" and cs:
                self.tfms_track(fm, cs, dep_ap, arr_ap, now)   # positions: for aircraft not heard here
            if mt in ("trackInformation", "boundaryCrossingUpdate", "oceanicReport"):
                continue
            if not cs:
                continue
            with self.lock:
                f = self.flights.get(cs)
            g = find(fm, "gufi")
            tg = (g.text or "").strip() if g is not None else ""
            if f and ((tg and f.get("tgufi") and tg != f["tgufi"]) or (dep_ap and f["from"] and dep_ap != f["from"])
                      or (f["arr_act"] and now - f["arr_t"] > 1800)):
                f = None   # the next flight under this callsign
            if not f:
                if not (self.near_airport(dep_ap) or self.near_airport(arr_ap)) or mt == "flightPlanCancellation":
                    continue
                f = {"cs": cs, "hex": "", "type": "", "from": dep_ap, "to": arr_ap, "dep_t": 0, "dep_act": 0, "arr_t": 0,
                     "arr_act": 0, "div": "", "div_t": 0}
            if tg:
                f["tgufi"] = tg
            f["from"] = f["from"] or dep_ap
            f["to"] = f["to"] or arr_ap
            if mt == "flightPlanCancellation":
                if "TIMEOUT" not in fm.get("fdTrigger", "") and not f["dep_act"]:
                    f["status"] = "CANCELLED"
            typ = find(fm, "aircraftModel")
            if typ is None:
                typ = find(fm, "flightAircraftSpecs")
            if typ is not None and typ.text and not f["type"]:
                f["type"] = typ.text.strip()[:5]
            for el in fm.iter():
                tag = local(el.tag)
                if tag in ("etd", "eta"):
                    t = iso_t(el.get("timeValue"))
                    kind = el.get(tag + "Type", "")
                    if not t:
                        continue
                    k = "dep" if tag == "etd" else "arr"
                    if kind == "ACTUAL" and t - now <= AHEAD_S:
                        f[k + "_t"], f[k + "_act"] = t, 1
                    elif not f[k + "_act"] and (kind != "SCHEDULED" or not f[k + "_t"]):
                        f[k + "_t"] = t
                    if tag == "etd" and kind == "CONTROLLED":
                        f["edct"] = t            # an EDCT: the time a delay program gave it
                elif tag in ("timeOfDeparture", "timeOfArrival") and el.text and el.get("estimated") == "false" \
                        and iso_t(el.text.strip()) - now <= AHEAD_S:
                    k = "dep" if tag == "timeOfDeparture" else "arr"
                    f[k + "_t"], f[k + "_act"] = iso_t(el.text.strip()), 1
            f["seen"] = now
            f["tfms"] = 1
            with self.lock:
                self.flights[cs] = f
            if f["dep_act"] and f["dep_t"]:
                self.add_event(f["from"], "D", cs, f["hex"], f["type"], "", f["dep_t"], f["to"], "TFMS")
            if f["arr_act"] and f["arr_t"]:
                self.add_event(f["to"], "A", cs, f["hex"], f["type"], "", f["arr_t"], f["from"], "TFMS")

    def tfms_near_position(self, body):
        """does a TFMS position report in this message fall near the receiver? Read from the
        text, without parsing: most are far away"""
        if "trackInformation" not in body:
            return False
        for la, lad, lam, las, lo, lod, lom, los in re.findall(
                r'latitudeDMS degrees="(\d+)" direction="(\w)\w*" minutes="(\d+)" seconds="(\d+)"/>.{0,80}?'
                r'longitudeDMS degrees="(\d+)" direction="(\w)\w*" minutes="(\d+)" seconds="(\d+)"', body):
            lat = (int(la) + int(lam) / 60 + int(las) / 3600) * (-1 if lad == "S" else 1)
            lon = (int(lo) + int(lom) / 60 + int(los) / 3600) * (-1 if lod == "W" else 1)
            if self.near(lat, lon):
                return True
        return False

    def tfms_flow(self, kind, body):
        root = ET.fromstring(body)
        now = time.time()
        if kind == "APTC":   # the runways in use and the arrival and departure rates
            for c in root.iter():
                if local(c.tag) != "airportConfigMessage":
                    continue
                ap = self.ap_id(text(c, "airport"))
                if not self.near_airport(ap):
                    continue
                cfg = {"arr": text(c, "arrRunwayConf"), "dep": text(c, "depRunwayConf"), "aar": text(c, "arrRate"),
                       "adr": text(c, "depRate"), "wx": text(c, "weather"), "t": iso_t(text(c, "updateTime")) or now}
                with self.lock:
                    self.aptc[ap] = cfg
            return
        # ground stops and ground delay programs, and their cancellations
        for adv in root.iter():
            if local(adv.tag) not in ("gsAdvisory", "gdpAdvisory", "gsCnxAdvisory", "gdpCnxAdvisory") and \
                    not local(adv.tag).endswith("Advisory"):
                continue
            ap = self.ap_id(text(adv, "airportId") or text(adv, "ctlElement"))
            if not self.near_airport(ap):
                continue
            cnx = kind.endswith("_CNX") or "CNX" in local(adv.tag).upper() or "CANCEL" in text(adv, "advisoryTypeName").upper()
            pk = "S" if kind.startswith("GS") else "G"
            with self.lock:
                if cnx:
                    self.programs.pop((ap, pk), None)
                    continue
                end = 0
                for tag in ("groundStopPeriod", "programPeriod", "cumulativeProgramPeriod"):
                    per = find(adv, tag)
                    if per is not None:
                        end = iso_t(text(per, "endTime"))
                        if end:
                            break
                end = end or iso_t(text(adv, "pgmExpTime"))
                ant = find(adv, "anticipatedDelays")
                flights = sum(1 for x in adv.iter() if local(x.tag) == "flightInfo")
                self.programs[(ap, pk)] = {"end": end, "t": now, "n": flights, "status": text(adv, "tmiStatus"),
                                           "avg": text(ant, "avgDelay") if ant is not None else "",
                                           "max": text(ant, "maxDelay") if ant is not None else "",
                                           "reason": text(adv, "impactingCondition") or text(adv, "causeText")}

    def delays(self):
        """[[airport, kind, text]] for faa.json, like the FAA's airport status: TFMS ground
        stops (S) and ground delay programs (G) in force"""
        now, out = time.time(), []
        with self.lock:
            for k in [k for k, p in self.programs.items() if (p["end"] and now > p["end"] + 600) or now - p["t"] > 12 * 3600]:
                del self.programs[k]
            for (ap, kind), p in sorted(self.programs.items()):
                if p["status"] == "PROPOSED":
                    continue
                hm = time.strftime("%H:%MZ", time.gmtime(p["end"])) if p["end"] else ""
                t = ("Ground stop" if kind == "S" else "Ground delay program") + (f" until {hm}" if hm else "")
                if p["avg"] and p["avg"] not in ("0", "0.0"):
                    t += f", delays average {float(p['avg']):.0f} min (max {p['max']})"
                if p["n"]:
                    t += f", {p['n']} flights"
                if p["reason"]:
                    t += f" ({p['reason'].lower()})"
                t += " [TFMS]"
                out.append([ap, kind, t])
        return out

    FDPS_END = re.compile(r"</(?:\w+:)?MessageCollection>\s*$")

    def fdps_trim(self, body):
        """a collection of flight messages with only those that concern the area: the rest are cut
        out as text before parsing, as most of a nationwide collection is about flights far away"""
        end = self.FDPS_END.search(body)
        if not end:
            return body
        head, *parts = body[:end.start()].split("<message ")
        if len(parts) < 2:
            return body
        keep = [p for p in parts if self.fdps_concerns("<message " + p)]
        self.fdps_kept[0] += len(keep)
        self.fdps_kept[1] += len(parts)
        if len(keep) == len(parts):
            return body
        return head + "".join("<message " + p for p in keep) + end.group(0)

    def fdps_concerns(self, body):
        """does any flight in this message (it may hold many) touch the receiver's area: an
        airport within NEAR_NM, a position within NEAR_NM, or a callsign already followed?
        Looked at without parsing, as a nationwide feed is mostly flights far away."""
        for a in re.findall(r'(?:departurePoint|arrivalPoint)="([A-Z0-9]{3,4})"', body):
            if self.near_airport(a):
                return True
        for la, lo in re.findall(r'<(?:\w+:)?pos[^>]*>\s*(-?[\d.]+)\s+(-?[\d.]+)', body):
            try:
                if self.near(float(la), float(lo)):
                    return True
            except ValueError:
                pass
        with self.lock:
            return any(cs in self.flights for cs in re.findall(r'aircraftIdentification="([A-Z0-9]+)"', body))

    # ---- STDDS TAIS: approach control (STARS) tracks with their flight data -------------------
    def tais(self, body, tracon):
        """an approach control's flight data: the aircraft's address, callsign, type, departure
        and destination, assigned altitude, scratchpads and flight rules. An approach control
        is near or far by the first position it sends: far ones are not decoded again."""
        if tracon not in self.tracon_near:
            m = re.search(r"<lat>(-?[\d.]+)</lat><lon>(-?[\d.]+)</lon>", body)
            if not m:
                return
            rx = self.rx()
            if not rx:
                return
            self.tracon_near[tracon] = self.near(float(m.group(1)), float(m.group(2)))
            if not self.tracon_near[tracon]:
                return
        root = ET.fromstring(body)
        now = time.time()
        src = text(root, "src") or tracon
        for rec in root.iter():
            if local(rec.tag) != "record":
                continue
            fp, tr = child(rec, "flightPlan"), child(rec, "track")
            if tr is not None:
                self.tais_track(src, tr, fp, child(rec, "enhancedData"), now)
            if fp is None:
                continue
            cs = text(fp, "acid")
            hexid = text(tr, "acAddress").lower() if tr is not None else ""
            if not cs or not hexid or hexid == "000000":
                continue
            ed = child(rec, "enhancedData")
            dep, dest = (text(ed, "departureAirport"), text(ed, "destinationAirport")) if ed is not None else ("", "")
            asg = text(fp, "assignedAltitude")
            info = {"cs": cs, "type": text(fp, "acType"), "from": dep, "to": dest, "tracon": text(root, "src") or tracon,
                    "asg": int(asg) if asg.isdigit() and asg != "0" else 0,
                    "sp": " ".join(x for x in (text(fp, "scratchPad1"), text(fp, "scratchPad2")) if x),
                    "rules": {"V": "VFR", "E": "VFR"}.get(text(fp, "flightRules"), text(fp, "flightRules")), "t": now}
            with self.lock:
                self.tais_ac[hexid] = info
                f = self.flights.get(cs)
                if f:   # the address and type for a flight plan without them
                    if f.get("tais"):
                        f["seen"] = now
                    f["hex"] = f["hex"] or hexid
                    f["type"] = f["type"] or info["type"]
                elif dep and dest and dep != dest and (self.near_airport(dep) or self.near_airport(dest)):
                    # one FDPS does not have, such as a VFR flight on flight following
                    self.flights[cs] = {"cs": cs, "hex": hexid, "type": info["type"], "from": dep, "to": dest, "dep_t": 0,
                                        "dep_act": 1, "arr_t": 0, "arr_act": 0, "div": "", "div_t": 0, "seen": now, "tais": 1}

    def tais_track(self, src, tr, fp, ed, now):
        """one approach control radar track: where it is (lat, lon), its velocity (vx, vy,
        knots east and north) and Mode C altitude, with the flight plan's callsign and type
        when it has one. Kept for tracks.json; the map draws the ones not heard here."""
        num = text(tr, "trackNum")
        if not num:
            return
        key = (src, num)
        st = text(tr, "status").lower()
        if st in ("drop", "dropped", "terminated", "deleted", "inactive"):
            with self.lock:
                self.tais_tracks.pop(key, None)
            return
        try:
            lat, lon = float(text(tr, "lat")), float(text(tr, "lon"))
        except ValueError:
            return
        with self.lock:
            t = self.tais_tracks.get(key) or {"cs": "", "hex": "", "type": "", "from": "", "to": "", "tracon": src}
            hexid = text(tr, "acAddress").lower()
            if hexid and hexid != "000000":
                if t["hex"] and hexid != t["hex"]:   # the track number given to another aircraft
                    t.update(cs="", type="", **{"from": "", "to": ""})
                t["hex"] = hexid
            if fp is not None:
                t["cs"] = text(fp, "acid") or t["cs"]
                t["type"] = text(fp, "acType") or t["type"]
            if ed is not None:
                t["from"] = text(ed, "departureAirport") or t["from"]
                t["to"] = text(ed, "destinationAirport") or t["to"]
            t["lat"], t["lon"] = lat, lon
            t["sq"] = text(tr, "reportedBeaconCode")
            alt = text(tr, "reportedAltitude")
            t["alt"] = int(alt) if alt.lstrip("-").isdigit() and alt != "0" else None   # 0: no Mode C
            try:
                vx, vy = float(text(tr, "vx")), float(text(tr, "vy"))
                t["gs"] = math.hypot(vx, vy)
                t["trk"] = math.degrees(math.atan2(vx, vy)) % 360 if t["gs"] >= 5 else None
            except ValueError:
                t["gs"] = t["trk"] = None
            t["t"] = iso_t(text(tr, "mrtTime")) or now
            t["seen"] = now
            self.tais_tracks[key] = t

    # ---- TFMS position reports ----------------------------------------------------------------
    @staticmethod
    def dms(el):
        """a TFMS latitudeDMS or longitudeDMS element as decimal degrees"""
        if el is None:
            return None
        try:
            v = float(el.get("degrees", 0)) + float(el.get("minutes", 0)) / 60 + float(el.get("seconds", 0)) / 3600
        except ValueError:
            return None
        return -v if el.get("direction", "") in ("SOUTH", "WEST") else v

    def tfms_track(self, fm, cs, dep_ap, arr_ap, now):
        """a trackInformation report (about once a minute for each flight the centres track):
        position, ground speed and altitude, no heading. The heading is taken from the last
        report, or towards the next point the FAA has the flight reaching."""
        ti = child(fm, "trackInformation")
        pos = find(ti, "position") if ti is not None else None
        if pos is None:
            return
        lat, lon = self.dms(find(pos, "latitudeDMS")), self.dms(find(pos, "longitudeDMS"))
        if lat is None or lon is None or not self.near(lat, lon):
            return
        gs = text(ti, "speed")
        alt = find(ti, "reportedAltitude")
        av = ""
        if alt is not None:
            for el in alt.iter():
                if local(el.tag) in ("simpleAltitude", "altitude") and (el.text or "").strip():
                    av = el.text.strip()
                    break
        av = re.sub(r"[^0-9]", "", av)
        t = iso_t(text(ti, "timeAtPosition")) or now
        with self.lock:
            old = self.tfms_tracks.get(cs)
            if old and old["t"] >= t:
                return
            trk = None
            if old and (old["lat"], old["lon"]) != (lat, lon) and t - old["t"] < 300:
                trk = bearing(old["lat"], old["lon"], lat, lon)
            else:
                nx = find(ti, "nextEvent")
                try:
                    nlat, nlon = float(nx.get("latitudeDecimal")), float(nx.get("longitudeDecimal"))
                    if (nlat, nlon) != (lat, lon):
                        trk = bearing(lat, lon, nlat, nlon)
                except (AttributeError, TypeError, ValueError):
                    pass
            if trk is None and old:
                trk = old.get("trk")
            f = self.flights.get(cs) or {}
            spec = find(fm, "flightAircraftSpecs")
            typ = (spec.text or "").strip()[:5] if spec is not None and spec.text else (old or {}).get("type", "")
            self.tfms_tracks[cs] = {"cs": cs, "hex": f.get("hex", ""), "type": f.get("type") or typ,
                                    "from": dep_ap or f.get("from", ""), "to": arr_ap or f.get("to", ""),
                                    "lat": lat, "lon": lon, "alt": int(av) * 100 if av else None,
                                    "gs": int(gs) if gs.isdigit() else None, "trk": trk, "t": t, "seen": now}

    def tracks_snapshot(self):
        """tracks.json: {"t", "src", "tais": [[callsign, hex, type, lat, lon, alt ft, speed kt,
        track, from, to, age s, squawk, approach control], ...],
        "tfms": [[callsign, hex, type, lat, lon, alt ft, speed kt, track, from, to, age s], ...]}:
        approach control radar tracks and TFMS position reports near the receiver. A flight
        in both is left out of tfms (the approach control's is newer). Aircraft heard here
        are left in: the page leaves out the ones it hears. Radar returns with no beacon
        code, address or callsign (primary targets: clutter, birds, weather) are left out,
        and an aircraft several approach controls see comes once, the newest report:
        by its address, else its callsign, else its squawk within 3 nm and 500 ft."""
        now = time.time()
        r = lambda v, n=0: None if v is None else round(v, n) if n else round(v)
        with self.lock:
            for k in [k for k, v in self.tais_tracks.items() if now - v["seen"] > TRACK_KEEP_S["tais"]]:
                del self.tais_tracks[k]
            for k in [k for k, v in self.tfms_tracks.items() if now - v["t"] > TRACK_KEEP_S["tfms"]]:
                del self.tfms_tracks[k]
            keep, by_id, by_sq = [], {}, {}
            for v in sorted(self.tais_tracks.values(), key=lambda v: (not (v["hex"] or v["cs"]), -v["t"])):   # named first, newest first
                if not (v["sq"] or v["hex"] or v["cs"]):
                    continue
                ids = [i for i in (v["hex"], v["cs"]) if i]
                if any(i in by_id for i in ids):
                    continue
                if not ids:
                    if any(abs(o["lat"] - v["lat"]) < 0.05 and abs(o["lon"] - v["lon"]) < 0.06
                           and (o["alt"] is None or v["alt"] is None or abs(o["alt"] - v["alt"]) <= 500)
                           for o in by_sq.get(v["sq"], ())):
                        continue
                for i in ids:
                    by_id[i] = v
                if v["sq"]:
                    by_sq.setdefault(v["sq"], []).append(v)
                keep.append(v)
            tais = [[v["cs"], v["hex"], v["type"], round(v["lat"], 5), round(v["lon"], 5), v["alt"], r(v["gs"]), r(v["trk"]),
                     v["from"], v["to"], round(max(0, now - v["t"]), 1), v["sq"], v["tracon"]]
                    for v in keep]
            in_tais = {v[0] for v in tais if v[0]} | {v[1] for v in tais if v[1]}
            tfms = [[v["cs"], v["hex"], v["type"], round(v["lat"], 5), round(v["lon"], 5), v["alt"], v["gs"], r(v["trk"]),
                     v["from"], v["to"], round(max(0, now - v["t"]), 1)]
                    for v in self.tfms_tracks.values() if v["cs"] not in in_tais and not (v["hex"] and v["hex"] in in_tais)]
        return {"t": round(now, 1), "src": "FAA SWIM STDDS TAIS, TFMS", "tais": tais, "tfms": tfms}

    # ---- TFDM, and TBFM's kinds: counted and examples kept ---------------------------------
    def sampled(self, name, body, props):
        """a message from a feed not read yet: counted by kind, and by the airport (TFDM) or centre
        (TBFM) it is from, with a few examples of each kind kept. TFDM names its kind in
        MESSAGE_TYPE; TBFM in DATA_CAT and DATA_GROUP and, for a flight, its airType. Empty
        heartbeats are only counted."""
        m = re.search(r"<(?:[\w.-]+:)?([A-Za-z][\w.-]*)[\s>/]", body[body.find("?>") + 2 if "?>" in body[:200] else 0:][:600])
        root = m.group(1) if m else ""
        if name == "TBFM":
            at = re.search(r'airType="(\w+)"', body[:2000])
            kind = "-".join(x for x in (props.get("DATA_CAT", ""), props.get("DATA_GROUP", ""), at.group(1) if at else "") if x) or root
            where = props.get("ARTCC", "")
        else:
            kind = props.get("MESSAGE_TYPE") or props.get("msgType") or root or "unknown"
            where = props.get("AERODROME", "")
        k = self.kinds.setdefault(name, {})
        k[kind] = k.get(kind, 0) + 1
        if where:
            w = self.kinds.setdefault(name + " from", {})
            w[where] = w.get(where, 0) + 1
        if not body.strip() or kind in ("Heartbeat", "hb-hb"):
            return
        self.keep_sample(name.lower() + "_" + re.sub(r"[^A-Za-z0-9_.-]", "_", kind)[:60],   # the properties read only for a sample kept
                         lambda: "<!-- " + repr(props)[:800].replace("--", "- -") + " -->\n" + body)

    # ---- TBFM: time-based metering ------------------------------------------------------------
    # The points TBFM gives times at, in the order a delay is read from: the meter fix (sfx, the
    # fix the flight is scheduled at; dfx and mfx usually the same place), the runway, then the
    # outer meter arcs (oma, ooa, o3a, o4a) further out.
    TBFM_POINTS = ("sfx", "dfx", "mfx", "rwy", "oma", "ooa", "o3a", "o4a")

    def tbfm(self, body, props):
        """a TBFM metering message (tbfmmeteringpublication 1.1). One <air> per message is one
        part of one flight, named by DATA_GROUP: flt (the flight plan; airType DEL when TBFM
        drops it), mrp (its meter fix, gate, runway and configuration), eta and sta (estimated
        and scheduled times at those points), sch (whether its schedule is frozen, suspended or
        set by hand). NEW gives every field; AMD only those that changed, an empty one cleared.
        <con> messages give an airport's rates and runway configuration, <oth><tmg> which
        centres are metering to it. Flights to or from airports near the receiver are kept."""
        self.sampled("TBFM", body, props)   # counted by kind
        cat, grp = props.get("DATA_CAT", ""), props.get("DATA_GROUP", "")
        if cat == "air":
            to, frm = self.ap_id(props.get("DEST_APT", "")), self.ap_id(props.get("DEPART_APT", ""))
            if not (self.near_airport(to) or self.near_airport(frm)):
                self.skipped["TBFM"] = self.skipped.get("TBFM", 0) + 1   # most of the country: not parsed
                return
        elif cat not in ("con", "oth") or grp not in ("aar", "rar", "mar", "gar", "aac", "tar", "tmg", ""):
            return   # adaptation (names of fixes and streams), interface status, sync markers
        root = ET.fromstring(body)
        src = (root.get("envSrce") or "").split(".")
        centre = src[1] if len(src) > 2 else props.get("ARTCC", "")
        now = time.time()
        with self.lock:
            for air in root.iter():
                tag = local(air.tag)
                if tag == "air":
                    self.tbfm_air(air, centre, now)
                elif tag in ("aar", "rar", "mar", "gar", "aac", "tar"):
                    self.tbfm_rate(tag, air, centre, now)
                elif tag == "tmg":
                    self.tbfm_metering(air, centre, now)

    def tbfm_air(self, air, centre, now):
        to, frm = self.ap_id(air.get("apt", "")), self.ap_id(air.get("dap", ""))
        key = (air.get("gufi") or air.get("aid", ""), to)
        if not key[0]:
            return
        if air.get("airType") == "DEL":
            self.meter.pop(key, None)
            return
        f = self.meter.get(key)
        if f is None:
            f = self.meter[key] = {"cs": "", "from": frm, "to": to, "type": "", "fix": "", "gate": "", "rwy": "",
                                   "cfg": "", "eta": {}, "sta": {}, "frozen": 0, "sus": 0, "man": 0, "rfz": 0,
                                   "centres": [], "etd": 0, "std": 0}
        f["cs"] = air.get("aid") or f["cs"]
        f["from"] = frm or f["from"]
        f["seen"] = now
        if centre and centre not in f["centres"]:
            f["centres"].append(centre)
        for part in air:
            p = local(part.tag)
            got = {local(c.tag): (c.text or "").strip() for c in part}
            if p == "flt":
                if "typ" in got:
                    # "B738/L", or with a weight class first: "H/B772/L"
                    f["type"] = next((x for x in got["typ"].split("/") if len(x) >= 2), "")
                for k in ("etd", "std"):
                    if k in got:
                        f[k] = iso_t(got[k])
            elif p == "mrp":
                # centres before the arrival one meter the flight to points of their own: the one that gives
                # a runway (the arrival airport's) wins, and the others count only until it is heard from
                if got.get("rwy") or not f.get("fix_rwy") or f.get("fix_by") == centre:
                    if got.get("rwy") or not f.get("fix_rwy"):
                        f["fix_by"], f["fix_rwy"] = centre, bool(got.get("rwy")) or f.get("fix_rwy", False)
                    for k, n in (("mfx", "fix"), ("gat", "gate"), ("rwy", "rwy"), ("cfg", "cfg")):
                        if k in got:
                            f[n] = got[k]
            elif p in ("eta", "sta"):
                # an eta block per meter fix the flight could cross; sta only for the one it is scheduled at
                times = f[p].setdefault(got.get("mfx", "") or f["fix"], {})
                for k, v in got.items():
                    if k.startswith(p + "_"):
                        if v:
                            times[k[4:]] = iso_t(v)
                        else:
                            times.pop(k[4:], None)
                if p == "sta" and got.get("mfx"):
                    f["fix"] = f["fix"] or got["mfx"]
            elif p == "sch":
                for k, n in (("sfz", "frozen"), ("sus", "sus"), ("man", "man"), ("rfz", "rfz")):
                    if k in got:
                        f[n] = 1 if got[k] == "YES" else 0

    def tbfm_rate(self, tag, el, centre, now):
        """an airport's rate (aar: arrivals, rar: a runway's, mar: a meter fix's, gar: a gate's,
        in aircraft an hour) or its configuration (aac); tar is the whole system's rate"""
        got = {local(c.tag): (c.text or "").strip() for c in el}
        tra = got.get("tra", "")
        aps = [self.ap_id(got["apt"])] if got.get("apt") else [ap for ap, a in self.meter_ap.items() if a["tra"] == tra]
        for ap in aps:
            if not self.near_airport(ap):
                continue
            a = self.meter_ap.setdefault(ap, {"tra": tra, "cfg": "", "aar": None, "tar": None, "rwy": {}, "fix": {}, "gate": {},
                                              "metering": {}, "t": 0})
            a["tra"], a["t"] = tra or a["tra"], now
            try:
                rate = int(float(got.get("rat", "")))
            except ValueError:
                rate = None
            if rate is not None and rate >= 900:   # 3600 when none is set: no airport takes 900 an hour
                rate = None
            if tag == "aac":
                a["cfg"] = got.get("cfg", a["cfg"])
            elif tag in ("aar", "tar"):
                a[tag] = rate
            else:
                name = got.get({"rar": "rwy", "mar": "mfx", "gar": "gat"}[tag], "")
                d = a[{"rar": "rwy", "mar": "fix", "gar": "gate"}[tag]]
                if name and rate is None:
                    d.pop(name, None)
                elif name:
                    d[name] = rate

    def tbfm_metering(self, el, centre, now):
        """which centres are metering flights to an airport (mas YES) and which are not"""
        tra = text(el, "tra")
        for tms in el.iter():
            if local(tms.tag) != "tms":
                continue
            got = {local(c.tag): (c.text or "").strip() for c in tms}
            ap = self.ap_id(got.get("apt", ""))
            if not ap or not self.near_airport(ap):
                continue
            a = self.meter_ap.setdefault(ap, {"tra": tra, "cfg": "", "aar": None, "tar": None, "rwy": {}, "fix": {}, "gate": {},
                                              "metering": {}, "t": 0})
            a["tra"], a["t"] = tra or a["tra"], now
            if got.get("ctr"):
                a["metering"][got["ctr"]] = 1 if got.get("mas") == "YES" else 0

    def meter_snapshot(self):
        """metering.json: {"t", "src", "flights": [[callsign, from, to, type, meter fix, gate, runway,
        STA at the meter fix, ETA there, STA at the runway, ETA there, delay s (STA - ETA, at the
        first point with both), flags (F frozen, S suspended, M set by hand, R runway frozen),
        centres]], "airports": {"KDFW": {"tra", "cfg", "aar", "tar", "rwy": {runway: rate},
        "fix": {meter fix: rate}, "gate": {gate: rate}, "metering": [centres metering now]}}}.
        Times are unix seconds, 0 when TBFM has none; a rate is aircraft an hour, null when none is set."""
        now, flights, airports = time.time(), [], {}
        with self.lock:
            for k in [k for k, f in self.meter.items() if now - f["seen"] > 2 * 3600
                      or max(list(f["sta"].get(f["fix"], {}).values()) + list(f["eta"].get(f["fix"], {}).values()), default=now) < now - 1800]:
                del self.meter[k]
            for k in [k for k, a in self.meter_ap.items() if now - a["t"] > 12 * 3600]:
                del self.meter_ap[k]
            for f in sorted(self.meter.values(), key=lambda f: (f["to"], f["cs"])):
                sta = f["sta"].get(f["fix"]) or (next(iter(f["sta"].values())) if len(f["sta"]) == 1 else {})
                eta = f["eta"].get(f["fix"]) or (next(iter(f["eta"].values())) if len(f["eta"]) == 1 else {})
                if not sta and not eta:
                    continue
                at_fix = lambda d: d.get("sfx") or d.get("dfx") or d.get("mfx") or 0
                delay = None
                for p in self.TBFM_POINTS:
                    if sta.get(p) and eta.get(p):
                        delay = round(sta[p] - eta[p])
                        break
                flags = "".join(c for c, n in (("F", "frozen"), ("S", "sus"), ("M", "man"), ("R", "rfz")) if f[n])
                flights.append([f["cs"], f["from"], f["to"], f["type"], f["fix"], f["gate"], f["rwy"],
                                round(at_fix(sta)), round(at_fix(eta)), round(sta.get("rwy", 0)), round(eta.get("rwy", 0)),
                                delay, flags, f["centres"]])
            for ap, a in self.meter_ap.items():
                airports[ap] = {"tra": a["tra"], "cfg": a["cfg"], "aar": a["aar"], "tar": a["tar"], "rwy": a["rwy"],
                                "fix": a["fix"], "gate": a["gate"], "metering": sorted(c for c, on in a["metering"].items() if on)}
        return {"t": round(now), "src": "FAA SWIM TBFM", "flights": flights, "airports": airports}

    # ---- STDDS -------------------------------------------------------------------------------
    def stdds(self, body, props):
        mex = props.get("mex", "")
        if mex == "SMES" and "asdexMsg" in body[:300]:
            self.asdex(body)
            return
        if mex == "SMES" and "SurfaceMovementEventMessage" not in body:   # other kinds (safety logic hold bars...): counted
            m = re.search(r"<(?:\w+:)?(\w+)[\s>]", body[body.find("?>") + 2 if "?>" in body[:100] else 0:][:300])
            k = "SMES:" + (m.group(1) if m else "unknown")
            self.stdds_kinds[k] = self.stdds_kinds.get(k, 0) + 1
            self.keep_sample("smes_" + k[5:40], body)
            if k == "SMES:SafetyLogicHoldBar":
                self.holdbar(body)
            return
        if mex == "SMES" and "SurfaceMovementEventMessage" in body:
            root = ET.fromstring(body)
            cs, ap = text(root, "callsign"), text(root, "airport")
            hexid, typ = text(root, "acAddress").lower(), text(root, "aircraftType")
            enh = find(root, "enhancedData")
            dep_ap, arr_ap = text(enh, "departureAirport"), text(enh, "destinationAirport")
            recs = [(text(r, "event"), text(r, "runway"), iso_t(text(r, "at"))) for r in root.iter() if local(r.tag) == "eventRecord"]
            for ev, rwy, at in recs:
                if ev not in ("on", "off", "runwayin", "runwayout", "spotin", "spotout"):
                    self.keep_sample(f"smes-{ev}", body)
                if ev in ("on", "off") and not rwy and at:
                    # a landing or take-off record often names no runway: the runway entered or left
                    # just after the landing, or entered just before the take-off, is the one
                    near = [(abs(t - at), r) for e, r, t in recs if r and t and e in ("runwayin", "runwayout")
                            and (-5 <= t - at <= 90 if ev == "on" else -300 <= t - at <= 5)]
                    rwy = min(near)[1] if near else ""
                if ev == "on":
                    self.add_event(ap, "A", cs, hexid, typ, self.rwy_end(rwy, cs, ap, "A", root), at, dep_ap, "SMES")
                elif ev == "off":
                    self.add_event(ap, "D", cs, hexid, typ, self.rwy_end(rwy, cs, ap, "D", root), at, arr_ap, "SMES")
        elif "DATISData" in body[:600]:
            root = ET.fromstring(body)
            ap, code, text_ = text(root, "airportID"), text(root, "atisCode"), text(root, "dataBody")
            if ap and code and self.near_airport(ap):
                kind = "A" if " ARR INFO" in text_ or "ARRIVAL INFO" in text_ else "D" if " DEP INFO" in text_ or "DEPARTURE INFO" in text_ else ""
                with self.lock:
                    self.atis[(ap, kind)] = {"code": code, "t": time.time(), "text": " ".join(text_.lstrip("- ").split())[:600], "kind": kind}
        elif mex == "APDS" and "RVRDataUpdateMessage" in body[:400]:
            root = ET.fromstring(body)
            ap = text(root, "airport")
            if not self.near_airport(ap):
                return
            rw = {}
            for rd in (r for r in root.iter() if local(r.tag) == "runwayData"):
                rid = text(rd, "numericRunwayID") + text(rd, "runwaySubID")
                vals = [text(rd, k) for k in ("touchdownVisualRange", "midpointVisualRange", "rolloutVisualRange")]
                vals = [int(v) * 100 for v in vals if v.isdigit() and int(v) > 0]   # 0 is a sensor with no reading
                if rid and vals:
                    rw[rid] = min(vals)    # hundreds of feet; 6,000 means 6,000 ft or more
                elif rid:
                    rw[rid] = 6000         # no reading now: an older low one is no longer true
            with self.lock:
                old = self.rvr.get(ap, ({}, 0))[0]
                old.update(rw)
                self.rvr[ap] = (old, time.time())
        elif mex == "TDES":
            self.tdes(body)

    # tags of tower departure events read here; a message with others is kept as a sample
    TDES_KNOWN = {"TowerDepartureEventMessage", "eventTime", "flightID", "aircraftID", "beaconCode", "aircraftType",
                  "computerID", "departureAirport", "clearanceDeliveryTime", "parkingGate", "enhancedData", "eramGufi",
                  "sfdpsGufi", "destinationAirport"}

    def tdes(self, body):
        """Tower departure events (TDES): the tower's departure clearances. Two kinds come:
        TowerDepartureEventMessage (the aircraft, airport, clearance time, gate) and
        TDLSCSPMessage, the clearance text itself, from which the departure procedure is
        read ("CLEARED TRUPR3 DEPARTURE"). Either one marks the aircraft as cleared to
        depart; a take-off time, should a message ever carry one, is a departure."""
        root = ET.fromstring(body)
        kind = local(root.tag)
        cs = text(root, "aircraftID")
        ap = text(root, "departureAirport") or text(root, "airportID")
        if len(ap) == 3:
            ap = "K" + ap
        if not cs or not ap or not self.near_airport(ap):
            return
        if kind == "TowerDepartureEventMessage":
            extra = sorted({local(e.tag) for e in root.iter()} - self.TDES_KNOWN)
            if extra:
                self.keep_sample("tdes-" + "-".join(extra)[:60], body)
            t = iso_t(text(root, "clearanceDeliveryTime") or text(root, "eventTime"))
            for e in root.iter():   # a take-off time, if this kind of message has one
                n = local(e.tag).lower()
                if ("takeoff" in n or "wheelsup" in n or n == "departuretime") and e.text:
                    self.add_event(ap, "D", cs, "", text(root, "aircraftType"), text(root, "departureRunway"), iso_t(e.text.strip()),
                                   text(root, "destinationAirport"), "TDES")
        elif kind == "TDLSCSPMessage":
            m = re.match(r"(\d\d)(\d\d)(\d{4})(\d\d)(\d\d)(\d\d)$", text(root, "time"))
            t = timegm((int(m[3]), int(m[1]), int(m[2]), int(m[4]), int(m[5]), int(m[6]))) if m else time.time()
        else:
            return
        with self.lock:
            c = self.cleared.setdefault((ap, cs), {"t": t, "type": "", "to": "", "gate": "", "sid": ""})
            c["t"] = min(c["t"], t) if abs(c["t"] - t) < 3 * 3600 else t
            c["type"] = text(root, "aircraftType") or c["type"]
            c["to"] = text(root, "destinationAirport") or c["to"]
            c["gate"] = text(root, "parkingGate") or c["gate"]
            sid = re.search(r"CLEARED (\w+) DEPARTURE", text(root, "dataBody"))
            if sid:
                c["sid"] = sid.group(1)
            elif "NO SID" in text(root, "dataBody"):
                c["sid"] = "no SID"

    # ---- surface surveillance (ASDE-X and ASSC) ------------------------------------------------
    def asdex(self, body):
        """an asdexMsg: surface surveillance's tracks at one airport, about once a second each.
        A full report names the aircraft (callsign, address, type, origin and destination);
        the ones after it give the track number and the new position only. The fused
        tracks (positionReport) cover every target, with or without ADS-B; the adsbReport
        ones repeat ADS-B aircraft under other track numbers and are left out."""
        m = re.search(r"<airport>(\w+)</airport>", body[:400])
        if not m or not self.near_airport(m.group(1)):
            self.skipped["STDDS"] = self.skipped.get("STDDS", 0) + 1   # most of the country: not parsed
            return
        if "<positionReport" not in body:
            return
        ap, now = m.group(1), time.time()
        root = ET.fromstring(body)
        with self.lock:
            tracks = self.surface.setdefault(ap, {})
            for rep in root:
                if local(rep.tag) != "positionReport":
                    continue
                tc = child(rep, "track")
                trk = (tc.text or "").strip() if tc is not None else ""
                if not trk:
                    continue
                full = rep.get("full") == "true"
                s = tracks.get(trk)
                if s is None:
                    if not full:
                        continue   # who it is comes in the next full report
                    s = tracks[trk] = {"cs": "", "hex": "", "type": "", "tgt": "", "from": "", "to": "", "air": 0}
                if full:
                    fid, info, enh = child(rep, "flightId"), child(rep, "flightInfo"), child(rep, "enhancedData")
                    cs = text(fid, "aircraftId")
                    s["cs"] = "" if cs in ("UNKN", "") else cs
                    s["hex"] = text(fid, "acAddress").lower() or s["hex"]
                    s["tgt"], s["type"] = text(info, "tgtType"), text(info, "acType") or s["type"]
                    s["from"], s["to"] = text(enh, "departureAirport") or s["from"], text(enh, "destinationAirport") or s["to"]
                pos = child(rep, "position")
                if pos is not None:
                    try:
                        s["lat"], s["lon"] = float(text(pos, "latitude")), float(text(pos, "longitude"))
                    except ValueError:
                        pass
                    alt = text(pos, "altitude")
                    if alt:
                        s["alt"] = float(alt)
                        s["air"] = 1 if child(pos, "flightLevel") is not None else 0   # surveillance gives a flight level once airborne
                mv = child(rep, "movement")
                if mv is not None:
                    try:
                        s["spd"], s["hdg"] = float(text(mv, "speed")), float(text(mv, "heading"))
                    except ValueError:
                        pass
                s["t"] = iso_t(text(rep, "time")) or now
                s["seen"] = now

    def surface_snapshot(self):
        """surface.json: {"t", "src", "airports": {"KDFW": [[callsign, hex, type, lat, lon, alt ft,
        speed kt, heading, from, to, airborne 0/1, age s], ...]}}; vehicles and unnamed targets left out"""
        now, out = time.time(), {}
        with self.lock:
            for ap, tracks in self.surface.items():
                for k in [k for k, s in tracks.items() if now - s["seen"] > 20]:
                    del tracks[k]
                rows = [[s["cs"], s["hex"], s["type"], round(s["lat"], 5), round(s["lon"], 5),
                         round(s["alt"]) if "alt" in s else None, round(s["spd"]) if "spd" in s else None,
                         round(s["hdg"]) if "hdg" in s else None, s["from"], s["to"], s["air"], round(now - s["t"], 1)]
                        for s in tracks.values() if "lat" in s and (s["cs"] or s["hex"]) and s["tgt"] != "vehicle"]
                if rows:
                    out[ap] = rows
        return {"t": round(now, 1), "src": "FAA SWIM STDDS SMES", "airports": out}

    @staticmethod
    def rwy_end(rwy, cs, ap, kind, root):
        """surface movement names the runway '17C/35C'; the end used is the one the
        aircraft was heading for, which the message does not say, so take the end
        whose number matches its track if it gives one, else the first"""
        if "/" not in rwy:
            return rwy
        a, b = rwy.split("/", 1)
        hdg = text(root, "heading") or text(root, "track_heading")
        try:
            h = float(hdg)
            na = int(re.match(r"\d+", a).group()) * 10
            return a if abs((h - na + 180) % 360 - 180) < 90 else b
        except (ValueError, AttributeError):
            return a

    # ---- connections -------------------------------------------------------------------------
    def run_feed(self, name):
        from solace.messaging.config.transport_security_strategy import TLS
        from solace.messaging.messaging_service import MessagingService
        from solace.messaging.resources.queue import Queue
        handler = {"FDPS": self.fdps, "STDDS": self.stdds, "TFMS": self.tfms, "TBFM": self.tbfm, "TFDM": self.tfdm}.get(name) or (lambda b, p: self.sampled(name, b, p))
        while True:
            s = feed_settings(name)
            svc = rx = None
            try:
                svc = (MessagingService.builder()
                       .from_properties({
                           "solace.messaging.transport.host": s["URL"],
                           "solace.messaging.service.vpn-name": s["VPN"],
                           "solace.messaging.authentication.scheme.basic.username": s["USER"],
                           "solace.messaging.authentication.scheme.basic.password": s["PASSWORD"],
                       })
                       .with_transport_security_strategy(TLS.create().with_certificate_validation(
                           ignore_expiration=False, validate_server_name=True, trust_store_file_path="/etc/ssl/certs"))
                       .build())
                svc.connect()
                rx = svc.create_persistent_message_receiver_builder().with_message_auto_acknowledgement().build(
                    Queue.durable_exclusive_queue(s["QUEUE"]))
                rx.start()
                self.connected[name] = time.time()
                self.log(f"SWIM {name}: connected")
                checked = 0
                while True:
                    m = rx.receive_message(5000)
                    if m is None:
                        continue
                    props = Props(m)
                    if Props.fast and checked < 20:   # the one-at-a-time read, checked on each feed's first messages
                        checked += 1
                        bad = props.check(("mex", "msgType", "srcTracon", "FDPS_DataType", "DATA_CAT", "MESSAGE_TYPE"))
                        if bad:
                            Props.fast = False
                            self.log(f"SWIM {name}: message properties are read in full again ({bad})")
                    mex = props.get("mex", "")
                    if name == "STDDS" and mex == "TAIS":
                        if props.get("msgType") != "FP" and self.saved.get("stdds_TAIS_" + props.get("msgType", "")[:10], 0) < 2:
                            raw = m.get_payload_as_string() or (m.get_payload_as_bytes() or b"").decode("utf-8", "replace")
                            self.keep_sample("stdds_TAIS_" + props.get("msgType", "")[:10], "<!-- " + repr(props)[:800].replace("--", "- -") + " -->\n" + raw)
                        if props.get("msgType") == "ST":   # the approach control's status (nas.py)
                            try:
                                self.tais_state(m.get_payload_as_string() or (m.get_payload_as_bytes() or b"").decode("utf-8", "replace"),
                                                props.get("srcTracon", ""))
                            except Exception:
                                pass
                        if props.get("msgType") != "FP" or self.tracon_near.get(props.get("srcTracon", "")) is False:
                            self.skipped[name] = self.skipped.get(name, 0) + 1
                            continue   # status messages, and approach controls far away: not even decoded
                        raw = m.get_payload_as_string() or (m.get_payload_as_bytes() or b"").decode("utf-8", "replace")
                        self.counts[name] = self.counts.get(name, 0) + 1
                        try:
                            self.tais(raw, props.get("srcTracon", ""))
                        except ET.ParseError:
                            pass
                        except Exception as e:
                            self.log(f"SWIM TAIS: message not read: {e}")
                        continue
                    if name == "STDDS" and mex not in ("SMES", "TDES", "APDS"):
                        # terminal automation (TAIS) and the rest: examples kept, to read them later
                        if self.saved.get("stdds_" + mex[:20], 0) < 5:
                            raw = m.get_payload_as_string() or (m.get_payload_as_bytes() or b"").decode("utf-8", "replace")
                            self.keep_sample("stdds_" + (mex or "none")[:20], "<!-- " + repr(props)[:800].replace("--", "- -") + " -->\n" + raw)
                        self.stdds_kinds[mex] = self.stdds_kinds.get(mex, 0) + 1
                        continue
                    body = m.get_payload_as_string()
                    if body is None:
                        raw = m.get_payload_as_bytes() or b""
                        if raw[:2] == b"\x1f\x8b":   # TFMS may send it gzipped
                            import gzip
                            raw = gzip.decompress(raw)
                        body = raw.decode("utf-8", "replace")
                    self.counts[name] = self.counts.get(name, 0) + 1
                    if time.time() - self.stats_logged.get(name, time.time()) > 900:
                        self.log(f"SWIM {name}: {self.counts[name]} messages, {self.skipped.get(name, 0)} not about this area"
                                 + (f", other kinds {dict(sorted(self.stdds_kinds.items()))}" if name == "STDDS" and self.stdds_kinds else "")
                                 + (f", kinds {dict(sorted(self.kinds[name].items()))}" if self.kinds.get(name) else "")
                                 + (f", from {dict(sorted(self.kinds[name + ' from'].items()))}" if self.kinds.get(name + " from") else "")
                                 + (f", flights parsed {self.fdps_kept[0]} of {self.fdps_kept[1]} in the collections read" if name == "FDPS" and self.fdps_kept[1] else "")
                                 + ("" if Props.fast else ", properties read in full"))
                        self.stats_logged[name] = time.time()
                    self.stats_logged.setdefault(name, time.time())
                    try:
                        handler(body, props)
                    except ET.ParseError:
                        pass
                    except Exception as e:
                        self.log(f"SWIM {name}: message not read: {e}")
            except Exception as e:
                self.connected.pop(name, None)
                self.log(f"SWIM {name}: {e}; reconnecting in 60 s")
            finally:
                for x in (rx, ):
                    try:
                        x and x.terminate()
                    except Exception:
                        pass
                try:
                    svc and svc.disconnect()
                except Exception:
                    pass
            time.sleep(60)

    def start(self):
        for name in configured():
            threading.Thread(target=self.run_feed, args=(name,), daemon=True, name=f"swim-{name}").start()

    # ---- the file ----------------------------------------------------------------------------
    def snapshot(self):
        now = time.time()
        with self.lock:
            for cs in [k for k, f in self.flights.items() if now - f.get("seen", 0) > KEEP_FLIGHT_S]:
                del self.flights[cs]
            for k in [k for k, e in self.events.items() if now - e["t"] > KEEP_EVENT_S]:
                del self.events[k]
            for k in [k for k, a in self.atis.items() if now - a["t"] > 3 * 3600]:
                del self.atis[k]
            for k in [k for k, c in self.cleared.items() if now - c["t"] > 2 * 3600]:
                del self.cleared[k]
            # cleared to depart, not yet seen taking off
            left = {(e["ap"], e["cs"]) for e in self.events.values() if e["kind"] == "D"}
            cleared = [[ap, cs, c["type"], c["to"], round(c["t"]), c["gate"], c["sid"]]
                       for (ap, cs), c in sorted(self.cleared.items(), key=lambda kv: kv[1]["t"])
                       if (ap, cs) not in left and not self.flights.get(cs, {}).get("dep_act")]
            # arr_actual: 1 landed, 0 not yet, 2 cancelled or dropped (not coming)
            gone = lambda f: 2 if f.get("status") in ("CANCELLED", "DROPPED") and not f["arr_act"] else f["arr_act"]
            flights = [[f["cs"], f["hex"], f["type"], f["from"], f["to"], round(f["dep_t"]), f["dep_act"],
                        round(f["arr_t"]), gone(f), "", "", f.get("div", ""),
                        round(f["edct"]) if f.get("edct") and not f["dep_act"] else 0] for f in self.flights.values()]
            airports = []
            for k in [k for k, c in self.aptc.items() if now - c["t"] > 12 * 3600]:
                del self.aptc[k]
            for ap in sorted({k[0] for k in self.atis} | set(self.rvr) | set(self.aptc)):
                a = [self.atis[k] for k in ((ap, ""), (ap, "A"), (ap, "D")) if k in self.atis]
                codes = "/".join(x["code"] for x in a)
                txt = "  ".join(x["text"] for x in a)
                rw, rt = self.rvr.get(ap, ({}, 0))
                low = " ".join(f"{r} {v}" for r, v in sorted(rw.items()) if v < 6000) if now - rt < 1800 else ""
                c = self.aptc.get(ap)
                cfg = ""
                if c:   # TFMS: "Arr 10L/10R  Dep 10L/10R  rates 36/36  IMC"
                    parts = [f"Arr {c['arr']}" if c["arr"] else "", f"Dep {c['dep']}" if c["dep"] else "",
                             f"rates {c['aar'] if c['aar'] not in ('', '0') else '-'}/{c['adr'] if c['adr'] not in ('', '0') else '-'}"
                             if c["aar"] not in ("", "0") or c["adr"] not in ("", "0") else "", c["wx"]]
                    cfg = "  ".join(x for x in parts if x)
                if codes or low or cfg:
                    airports.append([ap, codes, round(max([x["t"] for x in a], default=0)), txt, low, cfg])
            events = [[e["ap"], e["kind"], e["cs"], e["hex"], e["type"], e["rwy"], round(e["t"]), e["other"], e["src"]]
                      for e in sorted(self.events.values(), key=lambda e: e["t"])]
        return {"t": round(now), "src": "FAA SWIM", "feeds": sorted(self.connected), "flights": flights, "events": events,
                "airports": airports, "cleared": cleared}

    # ---- kept across restarts ----------------------------------------------------------------
    def routes(self):
        """{hex: [callsign, filed route, [[fix, eta], ...]]} for flights with a route or fixes,
        for routes/<xx>.json (the page reads the selected aircraft's)"""
        out = {}
        with self.lock:
            for f in self.flights.values():
                if f.get("hex") and (f.get("rt") or f.get("wp")):
                    out[f["hex"]] = [f["cs"], f.get("rt", ""), f.get("wp", [])]
            now = time.time()
            for h in [h for h, v in self.tais_ac.items() if now - v["t"] > 300]:
                del self.tais_ac[h]
            for h, v in self.tais_ac.items():   # the approach control's data, as the 5th element
                if v["asg"] or v["sp"] or v["rules"]:
                    t = {k: v[k] for k in ("tracon", "asg", "sp", "rules") if v[k]}
                    out.setdefault(h, [v["cs"], "", []]).append(t)
        return out

    def save(self, path):
        with self.lock:
            st = {"v": 2, "t": time.time(), "flights": self.flights, "events": list(self.events.values()),
                  "atis": [[k[0], k[1], v] for k, v in self.atis.items()],
                  "rvr": {ap: [rw, t] for ap, (rw, t) in self.rvr.items()},
                  "cleared": [[k[0], k[1], v] for k, v in self.cleared.items()],
                  "aptc": self.aptc, "programs": [[k[0], k[1], v] for k, v in self.programs.items()],
                  "meter": [[k[0], k[1], v] for k, v in self.meter.items()], "meter_ap": self.meter_ap,
                  "nas": self.nas_state()}
            data = json.dumps(st, separators=(",", ":"))
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            f.write(data)
        os.replace(tmp, path)

    def load(self, path):
        """what save() wrote, less what has gone stale since"""
        try:
            with open(path) as f:
                st = json.load(f)
        except FileNotFoundError:
            return 0
        except Exception as e:
            self.log(f"SWIM: {path} not read: {e}")
            return 0
        now = time.time()
        with self.lock:
            for cs, f in st.get("flights", {}).items():
                if now - f.get("seen", 0) <= KEEP_FLIGHT_S:
                    if st.get("v", 1) < 2:
                        f["div"], f["div_t"] = "", 0   # found before return legs were told apart: not trusted
                    for k in ("from", "to", "div"):   # saved before "HNL" was read as PHNL
                        if f.get(k):
                            f[k] = self.ap_id(f[k])
                    self.flights[cs] = f
            for e in st.get("events", []):
                if now - e.get("t", 0) <= KEEP_EVENT_S and e.get("t", 0) - now <= AHEAD_S:
                    self.events[(e["ap"], e["kind"], e["cs"])] = e
            for ap, kind, v in st.get("atis", []):
                if now - v.get("t", 0) <= 3 * 3600:
                    self.atis[(ap, kind)] = v
            for ap, (rw, t) in st.get("rvr", {}).items():
                self.rvr[ap] = (rw, t)
            for ap, cs, v in st.get("cleared", []):
                if now - v.get("t", 0) <= 2 * 3600:
                    self.cleared[(ap, cs)] = v
            for ap, v in st.get("aptc", {}).items():
                if now - v.get("t", 0) <= 12 * 3600:
                    self.aptc[ap] = v
            for ap, kind, v in st.get("programs", []):
                if not v.get("end") or now < v["end"] + 600:
                    self.programs[(ap, kind)] = v
            for gufi, to, v in st.get("meter", []):   # TBFM: pruned as usual by meter_snapshot
                self.meter[(gufi, to)] = v
            self.meter_ap.update(st.get("meter_ap", {}))
            self.nas_restore(st.get("nas", {}))
        return len(self.flights)
