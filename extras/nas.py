"""The parts of the FAA SWIM feeds that are not about one flight's times or position:
TFDM (the tower's flight data manager), the TFMS flow messages beyond ground stops,
delay programs and airport configurations, SFDPS's airspace, host and status
messages, and STDDS's safety logic hold bars and approach control status. Mixed
into swim.Swim, whose lock, airports and near_airport() these use; what they keep
is written to nas.json (nas_snapshot).

  TFDM   airport configuration, rates, demand, gridlock and closures; the
         tower's flights (off-block, taxi and runway times, runway, queue
         wait, delays); its traffic management restrictions. Airports near
         the receiver only.
  TFMS   deicing, restrictions (miles in trail and the like), general
         advisories, reroutes, flow constrained areas, program parameters
         (GS, GDP, AFP: flights, delays), slot lists, flights captured by a
         TMI, reroute amendments, route availability (RAPT), service status.
         Nationwide, with what concerns airports near the receiver marked.
  SFDPS  route and sector status (AIXM), each centre's host status
         (metering, RVSM), feed status
  STDDS  safety logic hold bars, approach control (TAIS) status
"""
import re
import time
import xml.etree.ElementTree as ET
from calendar import timegm


def _local(tag):
    return tag.rsplit("}", 1)[-1]


def _iso(s):
    if not s:
        return 0
    m = re.match(r"(\d{4})-(\d\d)-(\d\d)T(\d\d):(\d\d):(\d\d)", s.strip())
    return timegm(tuple(int(v) for v in m.groups())) if m else 0


def duration(s):
    """'PT7H2M', 'PT16M', 'PT0S', 'PT1H30M15S' -> seconds; None when not one"""
    m = re.match(r"P(?:(\d+)D)?T?(?:(\d+)H)?(?:(\d+)M)?(?:([\d.]+)S)?$", (s or "").strip())
    if not m or not any(m.groups()):
        return None
    d, h, mi, se = m.groups()
    return int(d or 0) * 86400 + int(h or 0) * 3600 + int(mi or 0) * 60 + round(float(se or 0))


def ddhhmm(s, ref):
    """a TFMS slot time 'DDHHMM' (day of month, UTC) -> unix seconds, in the month of ref
    or the one next to it, whichever is nearer"""
    s = (s or "").strip()
    if not re.match(r"\d{6}$", s) or not ref:
        return 0
    d, h, mi = int(s[:2]), int(s[2:4]), int(s[4:])
    y, mo = time.gmtime(ref)[:2]
    best = 0
    for dm in (-1, 0, 1):
        yy, mm = (y, mo + dm) if 1 <= mo + dm <= 12 else ((y - 1, 12) if mo + dm < 1 else (y + 1, 1))
        try:
            t = timegm((yy, mm, d, h, mi, 0))
        except (ValueError, OverflowError):
            continue
        if time.gmtime(t)[2] == d and (not best or abs(t - ref) < abs(best - ref)):
            best = t
    return best


def flat(el, prefix=""):
    """an element's leaves as {"a/b/c": text, "a/b@attr": value}, local names only;
    a repeated path keeps its first value (lists are read on their own)"""
    out = {}
    for a, v in el.attrib.items():
        out.setdefault(prefix + "@" + _local(a), v)
    kids = list(el)
    if not kids:
        if el.text and el.text.strip():
            out.setdefault(prefix, el.text.strip())
        return out
    for c in kids:
        for k, v in flat(c, (prefix + "/" if prefix else "") + _local(c.tag)).items():
            out.setdefault(k, v)
    return out


def kids(el, name):
    return [c for c in el.iter() if _local(c.tag) == name]


def txt(el, name):
    if el is None:
        return ""
    for c in el.iter():
        if c is not el and _local(c.tag) == name:
            return (c.text or "").strip()
    return ""


class NasMixin:
    def nas_init(self):
        self.tfdm_ap = {}       # airport -> configuration, rates, demand, gridlock, closures (TFDM)
        self.tfdm_flights = {}  # tfdmId -> the tower's flight (TFDM)
        self.tfdm_tmi = {}      # airport -> {tmi id: restriction} (TFDM)
        self.deicing = {}       # airport -> [status, time, remarks] (TFMS DICE)
        self.restrictions = {}  # restriction id -> restriction (TFMS RSTR)
        self.advisories = {}    # (advisory number, date) -> general advisory (TFMS GADV)
        self.reroutes = {}      # reroute id -> reroute (TFMS REROUTE)
        self.fcas = {}          # fca id -> flow constrained or evaluation area (TFMS FXA, AFP)
        self.params = {}        # (program kind, element) -> program parameters (TFMS PARAM)
        self.slots = {}         # (element, callsign) -> a slot in a ground stop or delay program (TFMS FADT)
        self.tmi_flights = {}   # callsign -> {fca name: entry time} (TFMS TMI_FLIGHT_LIST)
        self.amendments = {}    # callsign -> reroute amendment (TFMS TMI_UPDATE)
        self.rapt = {}          # (metroplex, route) -> route availability (TFMS RAPT)
        self.tfms_status = {}   # (service, function, facility, direction) -> [state, time, messages]
        self.route_status = {}  # (centre, route) -> OPEN / CLSD (SFDPS AIXM)
        self.sectors = {}       # centre -> {sector: [positions]} (SFDPS AIXM)
        self.hosts = {}         # centre -> its host computer's status (SFDPS HS)
        self.fdps_status = {}   # (centre, kind) -> [details, time, messages] (SFDPS STATUS)
        self.holdbars = {}      # airport -> {control: {lit, mask, t}}: runway safety logic hold bars (STDDS SMES)
        self.tais_status = {}   # approach control -> [mode, error, time] (STDDS TAIS)

    def near_code(self, code):
        """an airport named as TFMS does ('DFW', 'KDFW') near the receiver?"""
        code = (code or "").strip()
        return bool(code) and (self.near_airport(code) or (len(code) == 3 and self.near_airport("K" + code)))

    def any_near(self, s):
        """does a list such as 'BAYPO/ENDED/TPA' or 'SEA,PDX' name an airport near the receiver?"""
        return any(self.near_code(w) for w in re.findall(r"[A-Z0-9]{3,4}", s or ""))

    # ---- TFDM ---------------------------------------------------------------------------------
    def tfdm(self, body, props):
        self.sampled("TFDM", body, props)   # counted by kind, by airport
        kind = props.get("MESSAGE_TYPE", "")
        ap = props.get("AERODROME", "")
        if kind in ("", "Heartbeat") or not body.strip():
            return
        if ap and not self.near_airport(ap):
            self.skipped["TFDM"] = self.skipped.get("TFDM", 0) + 1   # most of the country: not parsed
            return
        root = ET.fromstring(body)
        now = time.time()
        with self.lock:
            if kind in ("FlightAdd", "FlightUpdate", "FlightDelete", "FlightDelay"):
                for fl in kids(root, "flight"):
                    self.tfdm_flight(kind, fl, ap, now)
            elif kind == "AirportInformation":
                self.tfdm_airport(root, now)
            elif kind == "TrafficManagementRestrictions":
                self.tfdm_restrictions(root, now)

    def tfdm_flight(self, kind, fl, ap, now):
        d = flat(fl)
        fid = d.get("flightIdentification/tfdmId") or d.get("flightPlan/tfdmIdOfFlightPlanUsedForSurfaceManagement")
        if not fid:
            return
        if kind == "FlightDelete":
            self.tfdm_flights.pop(fid, None)
            return
        f = self.tfdm_flights.get(fid)
        if f is None:
            f = self.tfdm_flights[fid] = {"cs": "", "ap": ap, "from": "", "to": "", "state": "", "obt": 0, "rwy_t": 0,
                                          "rwy_earliest": 0, "taxi": None, "queue": None, "rwy": "", "fix": "",
                                          "delay": None, "delay_why": "", "delay_tmi": ""}
        f["seen"] = now
        f["cs"] = d.get("flightIdentification@aircraftIdentification") or f["cs"]
        f["from"] = d.get("departure@departurePointText") or f["from"]
        f["to"] = d.get("arrival@destinationPointText") or f["to"]
        f["ap"] = ap or d.get("flightIdentification/tfdmIdCreatorAirport@locationIndicator") or f["ap"]
        f["state"] = d.get("flightStatus/tfdmFlightState@value") or f["state"]
        dep = f["from"] == f["ap"]
        side = "departure" if dep else "arrival"
        f["kind"] = "D" if dep else "A"
        obt = _iso(d.get("departure/offBlockTime/initial", ""))
        f["obt"] = obt or f["obt"]
        # the runway time: departure or arrival, the best estimate there is
        for k in ("runwayDepartureTime" if dep else "runwayArrivalTime",):
            t = _iso(d.get(f"{side}/{k}/estimated/time", "")) or _iso(d.get(f"{side}/{k}/actual/time", ""))
            f["rwy_t"] = t or f["rwy_t"]
            if f"{side}/{k}/actual/time" in d:
                f["rwy_actual"] = 1
            e = _iso(d.get(f"{side}/{k}/earliest/time", ""))
            f["rwy_earliest"] = e or f["rwy_earliest"]
        rw = d.get(f"{side}/runwayAssigned@runwayDesignator") or d.get(f"{side}/runwayPredicted@runwayDesignator")
        f["rwy"] = rw or f["rwy"]
        fix = d.get("departure/departureFix/designatedPoint") if dep else d.get("arrival/arrivalFix/designatedPoint")
        f["fix"] = fix or f["fix"]
        taxi = duration(d.get("departure/departureTaxiTime/totalEstimatedTaxiOutTime") if dep
                        else d.get("arrival/arrivalTaxiTime/totalEstimatedTaxiInTime"))
        f["taxi"] = taxi if taxi is not None else f["taxi"]
        q = duration(d.get("departure/departureTaxiTime/estimatedDepartureQueueWaitingTime"))
        f["queue"] = q if q is not None else f["queue"]
        cur = duration(d.get("departure/departureDelay/currentDelay"))
        if cur is not None:
            f["delay"] = cur
        if kind == "FlightDelay":
            dl = duration(d.get("departure/departureDelay/actualReportableDelay"))
            f["delay"] = dl if dl is not None else f["delay"]
            f["delay_why"] = d.get("departure/departureDelay/impactingCondition", f["delay_why"])
            f["delay_tmi"] = d.get("departure/departureDelay/tmiType", f["delay_tmi"])

    def tfdm_airport(self, root, now):
        ap = txt(root, "aerodrome")
        if not ap or not self.near_airport(ap):
            return
        a = self.tfdm_ap.setdefault(ap, {"cfg": "", "aar": None, "adr": None, "arr_rwy": {}, "dep_rwy": {}, "cfg_t": 0,
                                         "gridlock": "", "demand": [], "closures": {}, "t": 0})
        a["t"] = now
        cfg = next(iter(kids(root, "currentAirportConfiguration")), None)
        if cfg is not None:
            a["cfg"] = txt(cfg, "configName") or a["cfg"]
            a["cfg_t"] = _iso(txt(cfg, "startTime")) or a["cfg_t"]
            for k, name in (("aar", "airportArrivalRate"), ("adr", "airportDepartureRate")):
                el = next(iter(kids(cfg, name)), None)
                if el is not None and txt(el, "aircraftPerHour").isdigit():
                    a[k] = int(txt(el, "aircraftPerHour"))
            for k, name in (("arr_rwy", "runwayArrivalRates"), ("dep_rwy", "runwayDepartureRates")):
                el = next(iter(kids(cfg, name)), None)
                if el is not None:
                    a[k] = {txt(r, "runway"): int(txt(r, "aircraftPerHour")) for r in kids(el, "runwayRate")
                            if txt(r, "aircraftPerHour").isdigit()}
        g = next(iter(kids(root, "airportPredictedGridlock")), None)
        if g is not None:
            a["gridlock"] = txt(g, "gridlockState")
        dem = kids(root, "demandInformation")
        if dem:
            a["demand"] = [[_iso(txt(x, "startTime")), _iso(txt(x, "endTime")),
                            int(txt(x, "arrivalDemandCount") or 0), int(txt(x, "departureDemandCount") or 0)]
                           for x in dem if txt(x, "startTime")]
        for c in kids(root, "closureData"):
            cid = txt(c, "identification") or txt(c, "closureName")
            regions = sorted({r.get("name", "") for r in kids(c, "region") if r.get("name")})
            kind = sorted({_local(r.tag).replace("Regions", "") for r in c.iter() if _local(r.tag).endswith("Regions") and _local(r.tag) != "closedRegions"})
            if txt(c, "closureState") in ("DEACTIVATED", "DELETED", "CANCELLED"):
                a["closures"].pop(cid, None)
            else:
                a["closures"][cid] = [txt(c, "closureName"), txt(c, "closureState"), _iso(txt(c, "closureStartTime")),
                                      _iso(txt(c, "closureEndTime")), "/".join(kind), regions]

    def tfdm_restrictions(self, root, now):
        ap = txt(root, "aerodrome")
        if not ap or not self.near_airport(ap):
            return
        tm = self.tfdm_tmi.setdefault(ap, {})
        for t in kids(root, "tmi"):
            tid = txt(t, "identification")
            if not tid:
                continue
            if txt(t, "tmrAction") in ("DELETE", "REMOVE") or txt(t, "tmiStatus") in ("CANCELLED", "EXPIRED", "INACTIVE"):
                tm.pop(tid, None)
                continue
            mit, minit = txt(t, "milesInTrailSpacing"), txt(t, "minutesInTrailSpacing")
            tm[tid] = {"name": txt(t, "tmiName"), "type": txt(t, "tmiType"), "status": txt(t, "tmiStatus"),
                       "start": _iso(txt(t, "startTime")), "end": _iso(txt(t, "endTime")),
                       "ufn": txt(t, "untilFurtherNotice") == "true", "element": txt(t, "controlledElement"),
                       "restriction": txt(t, "restriction"), "mit": int(mit) if mit.isdigit() else 0,
                       "minit": int(minit) if minit.isdigit() else 0, "reason": txt(t, "reason"),
                       "by": txt(t, "requestingFacility"), "for": txt(t, "providingFacility"),
                       "apreq": txt(t, "tbfmApreqProgramId"), "t": now}

    # ---- TFMS flow ------------------------------------------------------------------------------
    TFMS_MORE = ("DICE", "RSTR", "GADV", "REROUTE", "FXA", "AFP", "PARAM", "FADT", "TMI_FLIGHT_LIST", "TMI_UPDATE", "RAPT")

    def tfms_more(self, kind, body):
        root = ET.fromstring(body)
        now = time.time()
        with self.lock:
            if "tfmsStatusOutput" in body[:3000]:
                for s in kids(root, "status"):
                    k = (txt(s, "service"), txt(s, "businessFunc"), txt(s, "facility"), txt(s, "direction"))
                    n = txt(s, "numberMsgs")
                    self.tfms_status[k] = [txt(s, "state"), _iso(txt(s, "time")), int(n) if n.isdigit() else None]
                return
            for fi in kids(root, "fiMessage"):
                kind = fi.get("msgType", kind)
                src = fi.get("sourceFacility", "")
                fn = getattr(self, "tfms_" + kind.lower(), None) if kind in self.TFMS_MORE else None
                if fn:
                    fn(fi, src, now)

    def tfms_dice(self, fi, src, now):
        for m in kids(fi, "deicingMessage"):
            ap = txt(m, "airport")
            if self.near_code(ap):
                # status: 1 deicing expected, 2 deicing in progress, 0 ended (the numbers TFMS sends)
                self.deicing[ap] = [txt(m, "status"), _iso(txt(m, "eventTime")), " ".join(txt(m, "remarks").split()), now]

    def tfms_rstr(self, fi, src, now):
        for m in kids(fi, "restrictionMessage"):
            rid = txt(m, "restrictionId")
            if not rid:
                continue
            # kept until its stop time (pruned in the snapshot); action is TFMS's code for what changed, as sent
            mv = txt(m, "mitValue")
            self.restrictions[rid] = {
                "facility": txt(m, "facility") or src, "elements": txt(m, "restrictedNasElements"),
                "airports": txt(m, "airports"), "type": txt(m, "restrictionType"), "cat": txt(m, "restrictionCategory"),
                "value": int(mv) if mv.isdigit() else None, "start": _iso(txt(m, "startTime")),
                "stop": _iso(txt(m, "stopTime")), "reason": txt(m, "reasonText"), "qualifier": txt(m, "qualifier"),
                "acft": txt(m, "aircraftType"), "remarks": " ".join(txt(m, "remarks").split()), "action": txt(m, "action"),
                "near": self.any_near(txt(m, "restrictedNasElements") + " " + txt(m, "airports")), "t": now}

    def tfms_gadv(self, fi, src, now):
        for m in kids(fi, "generalAdvisory"):
            k = (txt(m, "advisoryNumber"), txt(m, "dateSent")[:10])
            text_ = txt(m, "advisoryText")
            self.advisories[k] = {"n": k[0], "from": txt(m, "origin"), "sent": _iso(txt(m, "dateSent")),
                                  "title": txt(m, "advisoryTitle"), "facilities": txt(m, "facilities"),
                                  "start": _iso(txt(m, "startTime")), "end": _iso(txt(m, "endTime")),
                                  "text": text_[:4000], "near": self.any_near(txt(m, "advisoryTitle") + " " + text_[:1500]), "t": now}

    def tfms_reroute(self, fi, src, now):
        for m in kids(fi, "reroute"):
            g = next(iter(kids(m, "rerouteGeneralData")), None)
            if g is None:
                continue
            rid = txt(g, "rerouteId")
            if txt(g, "rerouteStatus") in ("PURGED", "CANCELLED", "EXPIRED") or txt(g, "tmiStatus") in ("PURGED", "CANCELLED"):
                self.reroutes.pop(rid, None)
                continue
            adv = next(iter(kids(m, "rerouteAdvisoryList")), None)
            segs = []
            for s in kids(m, "rerouteSegmentData"):
                orig = "/".join(c.text.strip() for c in kids(next(iter(kids(s, "originList")), s), "airport") if c.text)
                dest = "/".join(c.text.strip() for c in kids(next(iter(kids(s, "destinList")), s), "airport") if c.text)
                segs.append([orig, dest, txt(s, "routeSegment")])
            ends = " ".join(o + " " + d for o, d, _ in segs)
            self.reroutes[rid] = {"name": txt(g, "rerouteName"), "status": txt(g, "rerouteStatus"), "tmi": txt(g, "tmiId"),
                                  "start": _iso(txt(g, "rerouteStartTime")), "end": _iso(txt(g, "rerouteEndTime")),
                                  "adv": txt(adv, "advisoryNumber"), "action": txt(adv, "advisoryAction"),
                                  "area": txt(adv, "constrainedArea"), "reason": txt(adv, "reason"),
                                  "traffic": txt(adv, "includeTraffic"), "routes": segs[:60],
                                  "near": self.any_near(ends), "t": now}

    def tfms_fxa(self, fi, src, now):
        for m in kids(fi, "feaFca"):
            fid = txt(m, "fcaId")
            if txt(m, "tmiStatus") in ("PURGED", "DELETED", "CANCELLED"):
                self.fcas.pop(fid, None)
                continue
            aps = sorted({e.text.strip() for e in kids(m, "airportName") if e.text})
            self.fcas[fid] = {"name": txt(m, "fcaName"), "type": txt(m, "feaFcaType"), "status": txt(m, "tmiStatus"),
                              "reason": txt(m, "fcaReason"), "start": _iso(txt(m, "startTime")), "end": _iso(txt(m, "endTime")),
                              "airports": aps, "near": any(self.near_code(a) for a in aps), "t": now}

    def tfms_afp(self, fi, src, now):
        """an airspace flow program: kept with the areas, under its FCA's name"""
        for m in fi:
            name = txt(m, "afpName") or txt(m, "afpCtlElement")
            if not name:
                continue
            key = "afp." + name
            if txt(m, "tmiStatus") in ("PURGED", "CANCELLED") or "Cancel" in _local(m.tag):
                self.fcas.pop(key, None)
                continue
            self.fcas[key] = {"name": name, "type": "AFP", "status": txt(m, "tmiStatus"), "reason": "",
                              "start": _iso(txt(m, "startTime")), "end": _iso(txt(m, "endTime")), "airports": [],
                              "near": False, "t": now}

    def tfms_param(self, fi, src, now):
        for m in fi:
            el = txt(m, "elemName") or txt(m, "ctlProgram")
            if not el:
                continue
            kind = txt(m, "parametersType") or _local(m.tag).replace("param", "").replace("Updt", "")
            num = lambda n: (float(txt(m, n)) if re.match(r"-?[\d.]+$", txt(m, n)) else None)
            pr = next(iter(kids(m, "programRates")), None)   # the program's rate, an hour at a time from its start
            rates = [_iso(txt(pr, "startTime")), [int(txt(r, "programRate")) if txt(r, "programRate").isdigit() else None
                                                    for r in kids(pr, "rates")][:48]] if pr is not None else []
            self.params[(kind, el)] = {"kind": kind, "element": el, "type": txt(m, "elemType"), "state": txt(m, "tmiState"),
                                       "start": _iso(txt(m, "eventStartTime")), "end": _iso(txt(m, "eventEndTime")),
                                       "flights": num("totalFlights"), "affected": num("affectedFlights"),
                                       "delay_total": num("totalDelayAfter"), "delay_max": num("maxDelayAfter"),
                                       "delay_avg": num("averageDelayAfter"), "cause": txt(m, "impactingConditionCode"),
                                       "rates": rates, "near": self.near_code(el), "t": now}

    def tfms_fadt(self, fi, src, now):
        for m in kids(fi, "fadtBcast"):
            el, ref = txt(m, "controlElement"), _iso(txt(m, "reportTime")) or now
            near_el = self.near_code(el)
            # a new list replaces the last one for its element
            for k in [k for k in self.slots if k[0] == el]:
                del self.slots[k]
            for s in kids(m, "slot"):
                cs, dep, arr = txt(s, "aircraftId"), txt(s, "departureAirport"), txt(s, "arrivalAirport")
                if not cs or not (near_el or self.near_code(dep) or self.near_code(arr)):
                    continue
                self.slots[(el, cs)] = {"from": dep, "to": arr, "ctd": ddhhmm(txt(s, "controlledDepartureTime"), ref),
                                        "cta": ddhhmm(txt(s, "controlledArrivalTime"), ref), "type": txt(s, "controlType"),
                                        "exempt": txt(s, "exemptFlag") == "true", "t": now}

    def tfms_tmi_flight_list(self, fi, src, now):
        for fd in kids(fi, "flightData"):
            cs = txt(fd, "aircraftId")
            dep = txt(next(iter(kids(fd, "departurePoint")), fd), "airport")
            arr = txt(next(iter(kids(fd, "arrivalPoint")), fd), "airport")
            if not cs or not (self.near_code(dep) or self.near_code(arr) or cs in self.flights):
                continue
            areas = self.tmi_flights.setdefault(cs, {})
            for x in kids(fd, "fxaFlight"):
                name = txt(x, "fcaName")
                if name:
                    areas[name] = [_iso(txt(x, "entryTm")), _iso(txt(x, "exitTm")), now]

    def tfms_tmi_update(self, fi, src, now):
        for a in kids(fi, "rrAmendment"):
            cs = txt(a, "acid")
            if not cs or cs not in self.flights:
                continue
            self.amendments[cs] = {"tmi": txt(a, "tmiId"), "route": txt(a, "routeAmendment"), "status": txt(a, "amendmentStatus"),
                                   "at": _iso(txt(a, "amendmentTime")), "sector": txt(a, "controllingSector"), "t": now}

    def tfms_rapt(self, fi, src, now):
        for d in kids(fi, "RAPTData"):
            metro = txt(d, "Metroplex")
            for r in kids(d, "RAPTTimelineData"):
                route = txt(r, "RouteName")
                blocks = [[txt(b, "DepartureTime"), txt(b, "BlockageStatus")] for b in kids(r, "RAPTBlockageData")]
                self.rapt[(metro, route)] = {"trend": txt(r, "RouteTrend"), "blocks": blocks[:12], "t": now}

    # ---- SFDPS: airspace, hosts, status -----------------------------------------------------------
    def fdps_other(self, dt, body, props):
        centre = next((str(v) for k, v in props.items() if k.lower() in ("center", "artcc", "fdps_center", "fdps_artcc",
                                                                         "sourcefacility", "fdps_sourcefacility")), "")
        root = ET.fromstring(body)
        now = time.time()
        if not centre:
            centre = txt(root, "propSourceFacility") or txt(root, "artcc") or txt(root, "center")
        if not centre:   # the airspace messages name no centre in their body: kept, to find where it is
            self.keep_sample("fdps_" + dt + "_nocentre", "<!-- " + repr(props)[:800].replace("--", "- -") + " -->\n" + body)
        with self.lock:
            if dt == "AirspaceAIXM":
                for rs in kids(root, "RouteSegment"):
                    name = next((c.text.strip() for c in rs if _local(c.tag) == "name" and c.text), "")
                    st = txt(rs, "status")
                    if name and st:
                        self.route_status[(centre, name)] = [st, now]
                secs = {}
                for a in kids(root, "Airspace"):
                    des = txt(a, "designator")
                    if des:
                        secs[des] = [f.text.strip() for f in kids(a, "FAVnumber") if f.text and f.text.strip() not in ("-", "")]
                if secs:
                    self.sectors.setdefault(centre, {}).update(secs)
            elif dt == "ERGMP":
                hs = next(iter(kids(root, "HS")), None)
                if hs is not None:
                    v = {_local(c.tag).rsplit("_", 1)[0]: (c.text or "").strip() for c in hs}
                    self.hosts[centre] = {"status": v.get("operationalNativeStatus", ""), "metering": v.get("meteringStatus", ""),
                                          "rvsm": v.get("RVSMStatus", ""), "system": v.get("systemTypeId", ""),
                                          "shutdown": v.get("plannedShutdownStatus", ""), "t": now}
            elif dt == "STATUS":
                for s in kids(root, "status"):
                    c = txt(s, "artcc") or centre
                    n = txt(s, "numberOfMsgs")
                    self.fdps_status[(c, txt(s, "statusType"))] = [txt(s, "details"), _iso(txt(s, "time")),
                                                                   int(n) if n.isdigit() else None]

    # ---- STDDS: hold bars, approach control status --------------------------------------------------
    def holdbar(self, body):
        """a SafetyLogicHoldBar message: <airport>, <control> and <status>, a hex bit mask with
        a bit for each of the airport's runway safety logic hold bar lights, set when lit.
        Which hold bar a bit is depends on the airport's adaptation, which the FAA does not
        send: the lit bits are kept by number (bit 0 the last of the mask)."""
        m = re.search(r"<(?:\w+:)?airport>(\w+)<", body[:800])
        ap = (m.group(1) if len(m.group(1)) == 4 else "K" + m.group(1)) if m else ""
        if not ap or not self.near_airport(ap):
            return False
        root = ET.fromstring(body)
        mask = txt(root, "status")
        try:
            v = int(mask, 16) if mask else 0
        except ValueError:
            return False
        lit = [b for b in range(v.bit_length()) if v >> b & 1]
        with self.lock:
            self.holdbars.setdefault(ap, {})[txt(root, "control") or "1"] = {"lit": lit, "mask": mask, "t": time.time()}
        return True

    def tais_state(self, body, tracon):
        root = ET.fromstring(body)
        for s in kids(root, "TAStatus") or [root]:
            with self.lock:
                self.tais_status[tracon or txt(root, "src")] = [txt(s, "mode"), txt(s, "errCode"), time.time()]

    # ---- kept across restarts -----------------------------------------------------------------------
    # What the FAA sends seldom (an airport's configuration, restrictions, programs, advisories) is
    # saved with the flight plans (swim.save, under the lock), so a restart does not lose it until it
    # is sent again; stale entries are pruned as usual by nas_snapshot. Fast-changing state (slots,
    # route availability, hold bars, status) is not kept.
    NAS_KEEP = ("tfdm_ap", "tfdm_flights", "tfdm_tmi", "deicing", "restrictions", "reroutes", "fcas", "hosts", "sectors", "tmi_flights")

    def nas_state(self):
        st = {k: getattr(self, k) for k in self.NAS_KEEP}
        st["advisories"] = list(self.advisories.values())
        st["params"] = list(self.params.values())
        st["route_status"] = [[c, r, v] for (c, r), v in self.route_status.items()]
        return st

    def nas_restore(self, st):
        for k in self.NAS_KEEP:
            if isinstance(st.get(k), dict):
                getattr(self, k).update(st[k])
        for a in st.get("advisories", []):
            self.advisories[(a["n"], time.strftime("%Y-%m-%d", time.gmtime(a["sent"])))] = a
        for p in st.get("params", []):
            self.params[(p["kind"], p["element"])] = p
        for c, r, v in st.get("route_status", []):
            self.route_status[(c, r)] = v

    # ---- nas.json ---------------------------------------------------------------------------------
    def nas_snapshot(self):
        """nas.json: what the feeds say about the airspace system rather than one flight's times.
        Times are unix seconds (0 when none), durations seconds; "near" marks what names an
        airport within reach of the receiver. Sections:
          tfdm.airports  {airport: {cfg, cfg_t, aar, adr, arr_rwy, dep_rwy, gridlock,
                         demand: [[from, to, arrivals, departures]], closures: [[name, state, start,
                         end, kind, [regions]]]}}
          tfdm.flights   [[callsign, airport, "D"|"A", from, to, state, off-block, runway time,
                         earliest runway time, taxi s, queue wait s, runway, fix, delay s, why, tmi]]
          tfdm.restrictions  {airport: [{name, type, status, start, end, ufn, element, restriction,
                         mit, minit, reason, by, for, apreq}]}
          flow.deicing   {airport: [status, time, remarks]}
          flow.restrictions, advisories, reroutes, areas, programs: lists of dicts
          flow.slots     [[element, callsign, from, to, controlled departure, controlled arrival, type, exempt]]
          flow.captured  {callsign: {area: [entry, exit]}}
          flow.amendments {callsign: {tmi, route, status, at, sector}}
          flow.rapt      [[metroplex, route, trend, [[time, status]]]]
          status         {tfms: [[service, function, facility, direction, state, time, messages]],
                          fdps: [[centre, kind, details, time, messages]], hosts: {centre: {...}},
                          tais: {approach control: [mode, error, time]}}
          airspace       {routes: {centre: {route: status}}, sectors: {centre: {sector: [positions]}}}
          holdbars       {airport: {control: [lit hold bar bits]}}"""
        now = time.time()

        def prune(d, alive):
            for k in [k for k, v in d.items() if not alive(v)]:
                del d[k]

        with self.lock:
            prune(self.tfdm_flights, lambda f: now - f["seen"] < 6 * 3600 and
                  (not f["rwy_t"] or f["rwy_t"] > now - 3 * 3600) and (not f["obt"] or f["obt"] > now - 12 * 3600))
            prune(self.tfdm_ap, lambda a: now - a["t"] < 12 * 3600)
            for tm in self.tfdm_tmi.values():
                prune(tm, lambda t: (not t["end"] or t["end"] > now) and now - t["t"] < 24 * 3600)
            prune(self.deicing, lambda d: now - d[3] < 12 * 3600)
            prune(self.restrictions, lambda r: (r["stop"] or now + 1) > now and now - r["t"] < 24 * 3600)
            prune(self.advisories, lambda a: now - a["sent"] < 24 * 3600 or (a["end"] and a["end"] > now))
            prune(self.reroutes, lambda r: (not r["end"] or r["end"] > now) and now - r["t"] < 48 * 3600)
            prune(self.fcas, lambda f: (not f["end"] or f["end"] > now) and now - f["t"] < 7 * 86400)
            prune(self.params, lambda p: (not p["end"] or p["end"] > now) and now - p["t"] < 12 * 3600)
            prune(self.slots, lambda s: now - s["t"] < 6 * 3600 and (s["cta"] or now) > now - 3600)
            for cs in list(self.tmi_flights):
                prune(self.tmi_flights[cs], lambda v: now - v[2] < 6 * 3600 and (v[1] or now) > now - 3600)
                if not self.tmi_flights[cs]:
                    del self.tmi_flights[cs]
            prune(self.amendments, lambda a: now - a["t"] < 6 * 3600)
            prune(self.rapt, lambda r: now - r["t"] < 2 * 3600)
            prune(self.route_status, lambda r: now - r[1] < 24 * 3600)
            for ap in list(self.holdbars):
                prune(self.holdbars[ap], lambda h: now - h["t"] < 600)
                if not self.holdbars[ap]:
                    del self.holdbars[ap]
            prune(self.hosts, lambda h: now - h["t"] < 24 * 3600)
            drop_t = lambda d: {k: v for k, v in d.items() if k not in ("t",)}
            sort_t = lambda vals, key="start": sorted((drop_t(v) for v in vals), key=lambda v: (not v.get("near"), v.get(key) or 0))
            out = {
                "t": round(now), "src": "FAA SWIM",
                "tfdm": {
                    "airports": {ap: {**{k: a[k] for k in ("cfg", "cfg_t", "aar", "adr", "arr_rwy", "dep_rwy", "gridlock")},
                                      "demand": [x for x in a["demand"] if x[1] > now][:16],
                                      "closures": sorted(a["closures"].values())} for ap, a in sorted(self.tfdm_ap.items())},
                    "flights": [[f["cs"], f["ap"], f.get("kind", ""), f["from"], f["to"], f["state"], f["obt"], f["rwy_t"],
                                 f["rwy_earliest"], f["taxi"], f["queue"], f["rwy"], f["fix"], f["delay"], f["delay_why"], f["delay_tmi"]]
                                for f in sorted(self.tfdm_flights.values(), key=lambda f: (f["ap"], f["rwy_t"] or f["obt"]))],
                    "restrictions": {ap: sorted((drop_t(t) for t in tm.values()), key=lambda t: t["start"])
                                     for ap, tm in sorted(self.tfdm_tmi.items()) if tm},
                },
                "flow": {
                    "deicing": {ap: d[:3] for ap, d in sorted(self.deicing.items())},
                    "restrictions": sort_t(self.restrictions.values()),
                    "advisories": sorted((drop_t(a) for a in self.advisories.values()), key=lambda a: -a["sent"])[:80],
                    "reroutes": sort_t(self.reroutes.values()),
                    "areas": sort_t(self.fcas.values()),
                    "programs": sort_t(self.params.values()),
                    "slots": [[k[0], k[1], s["from"], s["to"], s["ctd"], s["cta"], s["type"], s["exempt"]]
                              for k, s in sorted(self.slots.items(), key=lambda kv: kv[1]["cta"])],
                    "captured": {cs: {n: v[:2] for n, v in a.items()} for cs, a in sorted(self.tmi_flights.items())},
                    "amendments": {cs: drop_t(a) for cs, a in sorted(self.amendments.items())},
                    "rapt": [[k[0], k[1], r["trend"], r["blocks"]] for k, r in sorted(self.rapt.items())],
                },
                "status": {
                    "tfms": [list(k) + v for k, v in sorted(self.tfms_status.items())],
                    "fdps": [list(k) + v for k, v in sorted(self.fdps_status.items())],
                    "hosts": {c: drop_t(h) for c, h in sorted(self.hosts.items())},
                    "tais": {k: v[:2] for k, v in sorted(self.tais_status.items()) if now - v[2] < 3600},
                },
                "airspace": {
                    "routes": {},
                    "sectors": {c: s for c, s in sorted(self.sectors.items())},
                },
                "holdbars": {ap: {c: h["lit"] for c, h in sorted(hb.items())} for ap, hb in sorted(self.holdbars.items())},
            }
            for (c, name), (st, _) in sorted(self.route_status.items()):
                out["airspace"]["routes"].setdefault(c, {})[name] = st
        return out
