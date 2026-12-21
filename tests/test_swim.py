#!/usr/bin/env python3
"""Tests for extras/swim.py, the FAA SWIM bridge, with messages in the formats
the FAA sends (tests/swim/, trimmed from real ones). Needs no FAA account and
no Solace client: the parsers are run on the files."""
import os
import sys
from calendar import timegm

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "extras"))
import swim  # noqa: E402

aps = swim.load_airports(os.path.join(HERE, "..", "html"))
assert len(aps) > 5000 and abs(aps["KOKC"][0] - 35.39) < 0.01, "airports from aero.bin"
read = lambda n: open(os.path.join(HERE, "swim", n), encoding="utf-8").read()
logs = []
s = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
T = lambda iso: timegm(tuple(int(v) for v in (iso[0:4], iso[5:7], iso[8:10], iso[11:13], iso[14:16], iso[17:19])))
swim.time.time = lambda: T("2026-12-19T07:00:00")   # the fixtures' morning, so nothing has expired

# flight plans: a flight into Oklahoma City is kept, one far away is not
s.fdps(read("fdps_flight.xml"), {"FDPS_DataType": "FlightFIXM"})
snap = s.snapshot()
assert [f[0] for f in snap["flights"]] == ["SWA615"], snap["flights"]
f = snap["flights"][0]
assert f[1:5] == ["ac8777", "B737", "KBNA", "KOKC"], f
assert f[5] == T("2026-12-19T05:21:00") and f[6] == 1, "actual departure time"
assert f[7] == T("2026-12-19T07:10:00") and f[8] == 0, "estimated arrival time"
assert not snap["events"], "Nashville is too far away for the board: " + repr(snap["events"])

# a diversion: an amendment gives the flight in the air a new destination
diverts = []
s.on_divert = lambda f, old, new: diverts.append((f["cs"], old, new))
s.fdps(read("fdps_flight.xml").replace('arrivalPoint="KOKC"', 'arrivalPoint="KTUL"'), {"FDPS_DataType": "FlightFIXM"})
f = s.snapshot()["flights"][0]
assert f[4] == "KTUL" and f[11] == "KOKC", f
assert any("SWA615 diverting to KTUL" in m for m in logs), logs
assert diverts == [("SWA615", "KOKC", "KTUL")], diverts
logs.clear()

# the next leg under the same callsign (the return of an out-and-back from a hub) is a new flight, not a diversion
FL = read("fdps_flight.xml")
back = FL.replace('arrivalPoint="KOKC"', 'arrivalPoint="KBNA"').replace('departurePoint="KBNA"', 'departurePoint="KTUL"') \
         .replace('<actual time="2026-12-19T05:21:00Z"/>', '<actual time="2026-12-19T06:50:00Z"/>')
s.fdps(back, {"FDPS_DataType": "FlightFIXM"})
f = [x for x in s.snapshot()["flights"] if x[0] == "SWA615"][0]
assert f[3:5] == ["KTUL", "KBNA"] and f[11] == "" and len(diverts) == 1, ("return leg, no diversion", f, diverts)
# with the same origin but a new FAA flight id: also a new flight
s.fdps(FL.replace('<flightStatus', '<gufi codeSpace="urn:uuid">aaaa</gufi><flightStatus', 1), {"FDPS_DataType": "FlightFIXM"})
s.fdps(FL.replace('<flightStatus', '<gufi codeSpace="urn:uuid">bbbb</gufi><flightStatus', 1).replace('arrivalPoint="KOKC"', 'arrivalPoint="KTUL"'),
       {"FDPS_DataType": "FlightFIXM"})
assert len(diverts) == 1, ("another flight id is another flight", diverts)
# and a real diversion of that flight still counts
s.fdps(FL.replace('<flightStatus', '<gufi codeSpace="urn:uuid">bbbb</gufi><flightStatus', 1).replace('arrivalPoint="KOKC"', 'arrivalPoint="KICT"'),
       {"FDPS_DataType": "FlightFIXM"})
assert diverts[-1] == ("SWA615", "KTUL", "KICT"), diverts
# after a diversion the FAA's messages name either airport for a while (N90BL "diverted" 205
# times): the flight stays diverted and it is reported once
G = FL.replace('<flightStatus', '<gufi codeSpace="urn:uuid">bbbb</gufi><flightStatus', 1)
to_tul, to_ict = G.replace('arrivalPoint="KOKC"', 'arrivalPoint="KTUL"'), G.replace('arrivalPoint="KOKC"', 'arrivalPoint="KICT"')
n, t0 = len(diverts), swim.time.time()
for i, m in enumerate([to_tul, to_ict, to_tul, to_ict, to_tul]):
    swim.time.time = lambda i=i: t0 + 60 * i
    s.fdps(m, {"FDPS_DataType": "FlightFIXM"})
    f = [x for x in s.snapshot()["flights"] if x[0] == "SWA615"][0]
    assert f[4] == "KICT" and f[11] == "KTUL", ("still diverted", i, f)
assert len(diverts) == n, ("no new diversion while the messages alternate", diverts[n:])
# when the first destination is all they name for 10 minutes, the flight goes back to it
for dt in (300, 700):
    swim.time.time = lambda dt=dt: t0 + 240 + dt
    s.fdps(to_tul, {"FDPS_DataType": "FlightFIXM"})
f = [x for x in s.snapshot()["flights"] if x[0] == "SWA615"][0]
assert f[4] == "KTUL" and f[11] == "", ("back to the first destination", f)
swim.time.time = lambda: t0
# put SWA615 back as it was for what follows
s.flights.pop("SWA615")
s.fdps(FL, {"FDPS_DataType": "FlightFIXM"})
s.fdps(FL.replace('arrivalPoint="KOKC"', 'arrivalPoint="KTUL"'), {"FDPS_DataType": "FlightFIXM"})
diverts.clear(); logs.clear(); s.events.clear()

# a landing reported by surface movement, with its runway
s.stdds(read("smes.xml"), {"mex": "SMES"})
ev = s.snapshot()["events"]
assert len(ev) == 1, ev
e = ev[0]
assert e[:6] == ["KOKC", "A", "AAL2441", "ac7e09", "A321", "17R"], e
assert e[6] == T("2026-12-19T06:22:48") and e[7] == "KSAN" and e[8] == "SMES", e
# the landing record often names no runway (KDFW): the runway it left just after is the one
s.events.clear()
s.stdds(read("smes.xml").replace("<event>on</event><runway>17R/35L</runway>", "<event>on</event>"), {"mex": "SMES"})
assert [e[5] for e in s.snapshot()["events"]] == ["17R"], s.snapshot()["events"]

# the same landing in a flight plan merges into the event and keeps the runway
s.add_event("KOKC", "A", "AAL2441", "", "", "", T("2026-12-19T06:23:00"), "KSAN", "FDPS")
ev = s.snapshot()["events"]
assert len(ev) == 1 and ev[0][5] == "17R" and ev[0][8] == "SMES", ev

# an "actual" take-off 10 hours ahead (FDPS sent one for WUP664) has not happened: no event,
# and the flight plan keeps it as a time, not as a departure
ahead = FL.replace('aircraftIdentification="SWA615"', 'aircraftIdentification="WUP664"') \
          .replace('departurePoint="KBNA"', 'departurePoint="KOKC"').replace('arrivalPoint="KOKC"', 'arrivalPoint="KRIC"') \
          .replace('<actual time="2026-12-19T05:21:00Z"/>', '<actual time="2026-12-19T17:00:00Z"/>')
assert ahead.count("WUP664") and ahead.count("17:00:00Z"), "the fixture changed"
s.fdps(ahead, {"FDPS_DataType": "FlightFIXM"})
snap = s.snapshot()
assert not [e for e in snap["events"] if e[2] == "WUP664"], snap["events"]
f = [x for x in snap["flights"] if x[0] == "WUP664"][0]
assert f[6] == 0, ("not departed", f)
s.add_event("KOKC", "D", "WUP665", "", "", "", T("2026-12-19T17:00:00"), "KRIC", "TFMS")
assert not [e for e in s.snapshot()["events"] if e[2] == "WUP665"], "no event in the future from any feed"
s.flights.pop("WUP664")

# tower departure events are departure clearances (real messages): cleared to depart,
# with the departure procedure from the clearance text and the gate from the event
s.stdds(read("tdes_pdc.xml"), {"mex": "TDES"})
s.stdds(read("tdes_event.xml"), {"mex": "TDES"})
s.stdds(read("tdes_pdc_nosid.xml"), {"mex": "TDES"})
cl = {(c[0], c[1]): c for c in s.snapshot()["cleared"]}
assert set(cl) == {("KOKC", "SWA3242"), ("KTUL", "ENY3597")}, cl
assert cl[("KOKC", "SWA3242")][2:] == ["B38M", "KMDW", T("2026-12-19T10:30:06"), "G", "TRUPR3"], cl
assert cl[("KTUL", "ENY3597")][6] == "no SID" and cl[("KTUL", "ENY3597")][3] == "KMIA", cl
assert not [e for e in s.snapshot()["events"] if e[1] == "D"], "a clearance is not a take-off"
# once it takes off it is no longer waiting
swim.time.time = lambda: T("2026-12-19T10:42:00")   # the clearances' morning: a take-off in the future would not count
s.add_event("KOKC", "D", "SWA3242", "", "B38M", "17R", T("2026-12-19T10:41:00"), "KMDW", "SMES")
swim.time.time = lambda: T("2026-12-19T07:00:00")
assert [c[1] for c in s.snapshot()["cleared"]] == ["ENY3597"]
s.events.pop(("KOKC", "D", "SWA3242"))   # in the future at 07:00: a reload would drop it

# the digital ATIS (it comes in the TDES feed) and runway visual range
s.stdds(read("datis.xml"), {"mex": "TDES", "msgType": "DD"})
s.stdds(read("rvr.xml"), {"mex": "APDS", "msgType": "RR"})
aps_out = {a[0]: a for a in s.snapshot()["airports"]}
k = aps_out["KOKC"]
assert k[1] == "B" and k[3].startswith("OKC ATIS INFO B 0552Z. 23003KT 10SM"), k
assert k[4] == "17R 1800", "only runways below 6,000 ft: " + repr(k)
# a reading of 0 is a sensor with nothing to report, not fog: it is not shown, and ends the older low one
s.stdds(read("rvr.xml").replace("<touchdownVisualRange>18<", "<touchdownVisualRange>0<").replace("<rolloutVisualRange>60<", "<rolloutVisualRange>0<", 1), {"mex": "APDS", "msgType": "RR"})
assert not [a for a in s.snapshot()["airports"] if a[0] == "KOKC" and a[4]], s.snapshot()["airports"]
s.stdds(read("rvr.xml"), {"mex": "APDS", "msgType": "RR"})
assert not any(e[2] == "" for e in s.snapshot()["events"]), "the ATIS is not a departure"

# the FAA's three-letter airport codes, as the plotter names the airports
s.airports.update({c: (0, 0) for c in ("KSEA", "PHNL", "PANC", "CYYZ", "TJSJ", "PAFA")})
assert [s.ap_id(c) for c in ("SEA", "HNL", "ANC", "YYZ", "SJU", "FAI", "KDFW", "XQZ", "SPS211008")] \
    == ["KSEA", "PHNL", "PANC", "CYYZ", "TJSJ", "PAFA", "KDFW", "XQZ", "SPS211008"]

# message properties are read one at a time where the Solace library allows; without it (here), in full
class FakeMsg:
    def get_properties(self):
        return {"mex": "SMES", "msgType": "FP"}
pr = swim.Props(FakeMsg())
assert pr.get("mex") == "SMES" and pr.get("srcTracon", "") == "" and dict(pr.items()) == FakeMsg().get_properties()
assert "SMES" in repr(pr) and pr.check(("mex",)) == ""

# a collection of flight messages is cut down to those about the area before it is parsed
far = FL.replace('aircraftIdentification="SWA615"', 'aircraftIdentification="FAR1"').replace('departurePoint="KBNA"', 'departurePoint="KSEA"') \
        .replace('arrivalPoint="KOKC"', 'arrivalPoint="KPDX"')
far = swim.re.sub(r"<(\w+:)?pos[^>]*>[^<]*</(\w+:)?pos>", "", far)
coll = lambda x: x[x.index("<message "):x.rindex("</message>") + len("</message>")]
both = FL[:FL.index("<message ")] + coll(far) + coll(FL) + FL[FL.rindex("</message>") + len("</message>"):]
s.fdps_kept[:] = [0, 0]
trimmed = s.fdps_trim(both)
assert "FAR1" not in trimmed and "SWA615" in trimmed and s.fdps_kept[0] < s.fdps_kept[1], s.fdps_kept
swim.ET.fromstring(trimmed)   # still one well-formed collection
assert s.fdps_trim(trimmed) == trimmed, "nothing cut when every message is about the area"

# a cancelled flight is not coming
s.fdps(read("fdps_flight.xml").replace('arrivalPoint="KOKC"', 'arrivalPoint="KTUL"').replace('fdpsFlightStatus="ACTIVE"', 'fdpsFlightStatus="CANCELLED"'), {})
assert s.snapshot()["flights"][0][8] == 2

# kept across a restart
import tempfile  # noqa: E402
path = os.path.join(tempfile.mkdtemp(), "swim.json")
s.save(path)
s2 = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
assert s2.load(path) == 1 and s2.snapshot()["flights"] == s.snapshot()["flights"], "flights reloaded"
assert s2.snapshot()["events"] == s.snapshot()["events"] and s2.snapshot()["airports"] == s.snapshot()["airports"]
assert s2.snapshot()["cleared"] == s.snapshot()["cleared"]
assert swim.Swim(aps, lambda: None, logs.append).load(path + ".missing") == 0

# old ones are dropped
s.events[("KOKC", "A", "AAL2441")]["t"] -= 3 * 3600
assert not [e for e in s.snapshot()["events"] if e[2] == "AAL2441"]

# settings: a feed is used only when all of its settings are given
os.environ.update({"SWIM_FDPS_URL": "tcps://x:55443", "SWIM_FDPS_VPN": "FDPS", "SWIM_FDPS_USER": "u", "SWIM_FDPS_QUEUE": "q"})
assert swim.configured() == []
os.environ["SWIM_FDPS_PASSWORD"] = "p"
assert swim.configured() == ["FDPS"]
assert not logs, logs
# the filed route and the fixes ahead (real messages for one flight, Nashville to Chicago: too far for
# the board, so it is taken as one already followed)
s.flights["SKW4698"] = {"cs": "SKW4698", "hex": "", "type": "", "from": "KBNA", "to": "KORD", "dep_t": 0, "dep_act": 0,
                        "arr_t": 0, "arr_act": 0, "div": "", "div_t": 0}
s.fdps(read("fdps_route_text.xml"), {"FDPS_DataType": "FlightFIXM"})
s.fdps(read("fdps_route_points.xml"), {"FDPS_DataType": "FlightFIXM"})
r = s.routes()
assert r["a6b4c3"][:2] == ["SKW4698", "KBNA.KRSTA4.OLSIE..IIU..HEVAN..BONNT.VEECK5.KORD/2241"], r
assert [w[0] for w in r["a6b4c3"][2]] == ["KBNA", "CERAH", "KRSTA", "OLSIE", "IIU"], r
assert r["a6b4c3"][2][1][1] == T("2026-12-20T21:31:00"), r["a6b4c3"][2]
import time  # noqa: E402
# a nationwide feed: messages about flights far away are passed over before parsing
far = '<flight><departure departurePoint="KSEA"/><arrival arrivalPoint="KPDX"/><flightIdentification aircraftIdentification="ASA1"/><pos>45.6 -122.6</pos></flight>'
assert not s.fdps_concerns(far)
assert s.fdps_concerns(far.replace("KPDX", "KOKC")), "arriving near the receiver"
assert s.fdps_concerns(far.replace("45.6 -122.6", "35.9 -97.1")), "passing over"
assert s.fdps_concerns(far.replace("ASA1", "SKW4698")), "a flight already followed"
# STDDS TAIS (a real message from Austin approach): the address, callsign, type, airports, assigned
# altitude and scratchpad; a flight FDPS did not have is made; an approach control far away is not read again
u = swim.Swim(aps, lambda: (32.0, -97.5), logs.append)
u.tais(read("stdds_tais_fp.xml"), "AUS")
assert u.tracon_near["AUS"] is True
v = u.tais_ac["a20471"]
assert (v["cs"], v["type"], v["from"], v["to"], v["asg"], v["sp"], v["rules"]) == ("SWA628", "B737", "MMSD", "KAUS", 35000, "DXE", "IFR"), v
assert u.flights["SWA628"]["hex"] == "a20471" and u.flights["SWA628"]["to"] == "KAUS", u.flights.get("SWA628")
assert u.routes()["a20471"] == ["SWA628", "", [], {"tracon": "AUS", "asg": 35000, "sp": "DXE", "rules": "IFR"}], u.routes()["a20471"]
u.tais(read("stdds_tais_fp.xml").replace("<lat>29.58339</lat><lon>-98.34833</lon>", "<lat>47.5</lat><lon>-122.3</lon>"), "S46")
assert u.tracon_near["S46"] is False
# TFMS (real messages): FAA estimates, metered and actual times, a cancellation that is only a
# timeout, a ground stop and an airport's runways and rates
t = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
t.near_airport = lambda a: a in aps   # all of them, for this test
swim.time.time = lambda: T("2026-12-20T22:00:00")   # the TFMS fixtures' evening: their actual times are past
for k in ("FlightTimes_1", "departureInformation_1", "arrivalInformation_1", "flightPlanCancellation_1", "GS_1", "APTC_1"):
    t.tfms(read(f"tfms_{k}.xml"), {})
f = t.flights["ENY3714"]
assert (f["from"], f["to"], f["type"], f["dep_act"]) == ("KBHM", "KDFW", "E170", 0), f
assert f["dep_t"] == T("2026-12-20T22:07:38") and f["arr_t"] == T("2026-12-20T23:40:38"), f
assert t.flights["EJA513"]["dep_t"] == T("2026-12-20T21:58:00") and not t.flights["EJA513"]["dep_act"]
y = t.flights["YEL12"]
assert y["arr_act"] == 1 and y["arr_t"] == T("2026-12-20T21:50:00") and y["dep_act"] == 1, y
assert ("KMEM", "A", "YEL12") in t.events and t.events[("KMEM", "A", "YEL12")]["src"] == "TFMS"
assert "DAL939" not in t.flights, "a flight plan dropped on a timeout is not a cancelled flight"
g = t.programs[("KSEA", "S")]
assert g["n"] == 8 and g["end"] == T("2026-12-20T22:45:00") and g["avg"] == "29.1", g
g["end"] = time.time() + 3600
d = t.delays()
assert d[0][:2] == ["KSEA", "S"] and "Ground stop until" in d[0][2] and "8 flights" in d[0][2] and "29 min" in d[0][2], d
assert t.aptc["KPDX"] == {"arr": "10L/10R", "dep": "10L/10R", "aar": "36", "adr": "36", "wx": "IMC", "t": T("2026-12-20T13:49:00")}, t.aptc
t.aptc["KPDX"]["t"] = time.time()
assert ["KPDX", "", 0, "", "", "Arr 10L/10R  Dep 10L/10R  rates 36/36  IMC"] in t.snapshot()["airports"], t.snapshot()["airports"]
# a controlled departure time (EDCT) from a delay program
t.tfms(read("tfms_FlightTimes_1.xml").replace('etdType="METERED"', 'etdType="CONTROLLED"'), {})
row = [r for r in t.snapshot()["flights"] if r[0] == "ENY3714"][0]
assert row[12] == T("2026-12-20T22:07:38"), row
# kept across a restart
t.save(path)
t2 = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
t2.load(path)
assert t2.programs.keys() == t.programs.keys() and t2.aptc == t.aptc
assert not logs, logs
swim.time.time = lambda: T("2026-12-19T07:00:00")
# surface surveillance (ASDE-X): the fused tracks at airports nearby, a partial update moving a known one
s3 = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
A = read("asdex.xml")
s3.stdds(A, {"mex": "SMES"})
s3.stdds(A.replace("<airport>KDFW</airport>", "<airport>KBOS</airport>"), {"mex": "SMES"})   # far away: not read
s3.stdds(A.replace("positionReport", "adsbReport"), {"mex": "SMES"})                          # the ADS-B copies: left out
sf = s3.surface_snapshot()
assert list(sf["airports"]) == ["KDFW"], sf
rows = {r[0]: r for r in sf["airports"]["KDFW"]}
assert set(rows) == {"ENY3378", "AAL1951"}, ("named aircraft only, no vehicle, no UNKN", rows)
e = rows["ENY3378"]
assert e[1:3] == ["a1fc3b", "E170"] and e[3:5] == [32.873, -97.0333] and e[5:8] == [569, 17, 355] and e[8:11] == ["KFAR", "KDFW", 0], e
assert rows["AAL1951"][10] == 1 and rows["AAL1951"][1] == "", ("airborne, no address", rows["AAL1951"])
assert e[11] == 1.0, "a second old"
assert s3.skipped.get("STDDS") == 1, s3.skipped
swim.time.time = lambda: T("2026-12-19T07:00:30")
assert not s3.surface_snapshot()["airports"], "tracks not heard for 20 s are dropped"
swim.time.time = lambda: T("2026-12-19T07:00:00")

# TAIS radar tracks for tracks.json: every track with its position, speed, track and altitude
w = swim.Swim(aps, lambda: (30.2, -97.7), logs.append)
swim.time.time = lambda: T("2026-12-20T21:58:21")
w.tais(read("stdds_tais_fp.xml"), "AUS")
tk = w.tracks_snapshot()
rows = {r[1]: r for r in tk["tais"]}
r = rows["a20471"]
assert r[0] == "SWA628" and r[2] == "B737" and r[3:5] == [29.58339, -98.34833] and r[5] == 20000, r
assert r[6] == 364 and r[7] == 20, ("speed and track from vx 127, vy 341", r)
assert r[8:10] == ["MMSD", "KAUS"] and r[11] == "4551" and r[12] == "AUS" and len(r) == 13, r
assert 0.5 < r[10] < 1, ("its age", r[10])
assert rows["a8e1c9"][0] == "N6710B", rows
# the same aircraft from a neighbouring approach control comes once; one with only a squawk, near another
# with that squawk, too; a primary radar return (no squawk, address or callsign) not at all
TA = read("stdds_tais_fp.xml")
w.tais(TA.replace("<src>AUS</src>", "<src>SAT</src>"), "SAT")
assert sorted(r[1] for r in w.tracks_snapshot()["tais"]) == sorted(rows), "each once: " + repr(w.tracks_snapshot()["tais"])
bare = lambda num, lat, sq: ("<src>AUS</src><record><track><trackNum>" + num + "</trackNum><mrtTime>2026-12-20T21:58:20.292Z</mrtTime><status>active</status>"
                             f"<lat>{lat}</lat><lon>-97.9</lon><vx>0</vx><vy>100</vy><reportedBeaconCode>{sq}</reportedBeaconCode>"
                             "<reportedAltitude>" + ("0" if not sq else "5500") + "</reportedAltitude></track></record>")
w.tais(TA.split("<src>")[0] + bare("9001", 30.0, "1200") + bare("9002", 30.01, "1200") + bare("9003", 30.5, "1200") + bare("9004", 30.2, "")
       + "</ns2:TATrackAndFlightPlan>", "AUS")
sq = [r for r in w.tracks_snapshot()["tais"] if not r[1]]
assert sorted(r[3] for r in sq) == [30.0, 30.5] or sorted(r[3] for r in sq) == [30.01, 30.5], ("1200 near 1200 once, far apart twice, no primary", sq)
w.tais(TA.replace("<status>active</status><acAddress>a20471", "<status>drop</status><acAddress>a20471"), "AUS")
w.tais(TA.replace("<src>AUS</src>", "<src>SAT</src>").replace("<status>active</status><acAddress>a20471", "<status>drop</status><acAddress>a20471"), "SAT")
assert "a20471" not in {r[1] for r in w.tracks_snapshot()["tais"]}, "a dropped track goes"
swim.time.time = lambda: T("2026-12-20T21:58:45")
assert not w.tracks_snapshot()["tais"], "tracks not updated for 20 s go"

# TFMS position reports: one near the receiver (Colorado Springs) is kept, with its altitude, speed and a
# track towards the next point; a second report gives the track from the last; far away, none
x = swim.Swim(aps, lambda: (38.8, -104.7), logs.append)
swim.time.time = lambda: T("2026-12-20T21:51:10")
TI = read("tfms_trackInformation.xml")
x.tfms(TI, {})
r = x.tracks_snapshot()["tfms"]
assert len(r) == 1 and r[0][0] == "LN129JW" and r[0][8:10] == ["KFMN", "KCOS"], r
assert abs(r[0][3] - 38.785) < 0.001 and abs(r[0][4] + 104.6383) < 0.001 and r[0][5] == 11000 and r[0][6] == 212, r[0]
assert r[0][7] == 3, ("towards the next point, a little east of north", r[0][7])
assert r[0][10] == 12, r[0]
x.tfms(TI.replace('degrees="38" direction="NORTH" minutes="47" seconds="06"', 'degrees="38" direction="NORTH" minutes="50" seconds="06"')
       .replace("21:50:58Z</nxcm:timeAtPosition>", "21:51:58Z</nxcm:timeAtPosition>"), {})
r = x.tracks_snapshot()["tfms"]
assert r[0][7] in (0, 360) and abs(r[0][3] - 38.835) < 0.001, ("north, from the last report", r[0])
y = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
y.tfms(TI, {})
assert not y.tracks_snapshot()["tfms"] and y.skipped.get("TFMS") == 1, "far away: not parsed"
w.tais(read("stdds_tais_fp.xml").replace("SWA628", "LN129JW"), "AUS")   # in both: TAIS only
swim.time.time = lambda: T("2026-12-20T21:58:21")
x.tais_tracks = w.tais_tracks
assert not x.tracks_snapshot()["tfms"], "a flight the approach control has is left out of tfms"
swim.time.time = lambda: T("2026-12-19T07:00:00")

# TBFM metering: a flight to DFW with its meter fix, runway, ETAs and STAs and a frozen schedule;
# far airports (HOU) not kept; a flight TBFM deletes goes; DFW's rates, configuration and which
# centres meter to it; a rate of 3600 (none set) and an airport far away (SLC) left out
m = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
for line in read("tbfm.xml").splitlines()[1:]:
    kind, body = line.split("|", 1)
    cat, grp = kind.split()
    to = swim.re.search(r'apt="(\w+)"', body)
    frm = swim.re.search(r'dap="(\w+)"', body)
    m.tbfm(body, {"DATA_CAT": cat, "DATA_GROUP": grp, "ARTCC": "ZFW", "DEST_APT": "K" + to.group(1) if to else "DEST_APT",
                  "DEPART_APT": "K" + frm.group(1) if frm else "DEPART_APT"})
# an adjacent centre metering it to a point of its own does not replace the arrival centre's meter fix
m.tbfm(read("tbfm.xml").splitlines()[2].split("|", 1)[1].replace("TMA.ZFW", "TMA.ZKC").replace("<mfx>BOOVE</mfx>", "<mfx>ZKC_MP</mfx>").replace("<rwy>17C</rwy>", "<rwy/>"),
       {"DATA_CAT": "air", "DATA_GROUP": "mrp", "DEST_APT": "KDFW", "DEPART_APT": "KMIA"})
mj = m.meter_snapshot()
assert [f[0] for f in mj["flights"]] == ["AAL1793"], ("DFW kept, HOU far, ENY3378 deleted", mj["flights"])
f = mj["flights"][0]
assert f[1:7] == ["KMIA", "KDFW", "B738", "BOOVE", "BOOVE_GATE", "17C"], f
assert f[7] == T("2026-12-19T07:14:30") and f[8] == T("2026-12-19T07:10:00"), ("STA and ETA at the meter fix", f)
assert f[9] == T("2026-12-19T07:26:30") and f[10] == T("2026-12-19T07:22:00"), ("at the runway, the ETA from an amendment", f)
assert f[11] == 270 and f[12] == "F" and f[13] == ["ZFW", "ZKC"], ("4 1/2 min of delay at the meter fix, frozen", f)
a = mj["airports"]
assert set(a) == {"KDFW"}, ("SLC is far", a)
assert a["KDFW"] == {"tra": "D10", "cfg": "SOUTH_17C_17L", "aar": 96, "tar": 110, "rwy": {"17C": 36}, "fix": {"BOOVE": 24},
                     "gate": {}, "metering": ["ZFW", "ZHU"]}, a["KDFW"]
assert m.skipped.get("TBFM") == 1 and m.kinds["TBFM"]["air-sta-NEW"] == 3, (m.skipped, m.kinds)
swim.time.time = lambda: T("2026-12-19T08:00:00")
assert not m.meter_snapshot()["flights"], "gone half an hour after its times"
swim.time.time = lambda: T("2026-12-19T07:00:00")

# nas.py: TFDM, the other TFMS flow messages, SFDPS airspace and status, TAIS status (tests/swim/nas/, real
# messages trimmed). Which airports count as near is set here, so one receiver covers them all.
import ast
NAS = os.path.join(HERE, "swim", "nas")
def nas_msg(name):
    b = open(os.path.join(NAS, name), encoding="utf-8").read()
    m = swim.re.match(r"<!-- (\{.*?\}) -->\s*", b, swim.re.S)
    return (b[m.end():], ast.literal_eval(m.group(1))) if m else (b, {})
n = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
NEAR = {"KAUS", "KMIA", "KFLL", "KLGA", "KSJC", "KRDU", "KRSW", "KSEA", "KMBS", "KIAH"}
n.near_airport = lambda ap: ap in NEAR
swim.time.time = lambda: T("2026-12-20T23:00:00")
for f in ("tfdm_FlightAdd.xml", "tfdm_FlightUpdate.xml", "tfdm_FlightDelay.xml", "tfdm_AirportInformation.xml",
          "tfdm_AirportInformation_fll.xml", "tfdm_AirportInformation_demand.xml", "tfdm_TMR.xml"):
    n.tfdm(*nas_msg(f))
b, pr = nas_msg("tfdm_FlightDelete.xml")
n.tfdm(b, dict(pr, MESSAGE_TYPE="FlightAdd"))
assert "DAL716" in [f[0] for f in n.nas_snapshot()["tfdm"]["flights"]], "added"
n.tfdm(b, pr)
n.tfdm(b, dict(pr, AERODROME="KDEN"))
j = n.nas_snapshot()
fl = {f[0]: f for f in j["tfdm"]["flights"]}
assert sorted(fl) == ["AAL339", "EJA972", "SWA3298"], ("DAL716 deleted", sorted(fl))
assert fl["SWA3298"][1:6] == ["KAUS", "A", "KONT", "KAUS", "EN_ROUTE"] and fl["SWA3298"][7] == T("2026-12-20T23:30:00"), fl["SWA3298"]
assert fl["SWA3298"][9] == 780 and fl["SWA3298"][11:13] == ["18L", "DILLO"], ("taxi in 13 min, runway, arrival fix", fl["SWA3298"])
assert fl["AAL339"][2] == "D" and fl["AAL339"][7] == T("2026-12-21T22:02:00") and fl["AAL339"][9:11] == [25320, 24240], fl["AAL339"]
assert fl["EJA972"][13:16] == [960, "VOL:VOLUME", "MIT"], ("16 min of delay for miles in trail", fl["EJA972"])
assert n.skipped["TFDM"] == 1, "far away: not parsed"
sj = j["tfdm"]["airports"]["KSJC"]
assert (sj["cfg"], sj["aar"], sj["adr"], sj["arr_rwy"]) == ("30s", 52, 40, {"30L": 32, "30R": 32}), sj
assert sj["closures"] == [["RS_D", "ACTIVATED", T("2026-02-22T19:46:23"), 0, "taxiway", ["Taxiway_V"]]], sj["closures"]
assert (j["tfdm"]["airports"]["KFLL"]["cfg"], j["tfdm"]["airports"]["KFLL"]["dep_rwy"]) == ("EAST_BY_DTA", {"10R": 50, "10L": 50}), j["tfdm"]["airports"]["KFLL"]
swim.time.time = lambda: T("2026-12-21T04:40:00")
rs = n.nas_snapshot()["tfdm"]["airports"]["KRSW"]
assert rs["demand"] == [[T("2026-12-21T04:30:00"), T("2026-12-21T04:45:00"), 2, 0], [T("2026-12-21T04:45:00"), T("2026-12-21T05:00:00"), 3, 0]], rs
assert rs["gridlock"] == "NO_PREDICTED_GRIDLOCK", rs
swim.time.time = lambda: T("2026-12-20T23:00:00")
assert [t["type"] for t in j["tfdm"]["restrictions"]["KRDU"]] == ["APREQ", "SWAP", "GDP"], j["tfdm"]["restrictions"]

swim.time.time = lambda: T("2026-12-20T12:30:00")
n.flights["AAL2760"] = {"cs": "AAL2760"}
for f in sorted(os.listdir(NAS)):
    if f.startswith("tfms_"):
        n.tfms(*nas_msg(f))
fw = n.nas_snapshot()["flow"]
assert fw["deicing"] == {"MBS": ["2", T("2026-12-20T12:05:00"), ""]}, fw["deicing"]
r = fw["restrictions"][0]
assert (r["airports"], r["value"], r["cat"], r["near"]) == ("FLL", 15, "MIT", True), r
assert fw["advisories"][0]["title"].startswith("ATCSCC ADVZY 020") and not fw["advisories"][0]["near"], fw["advisories"]
assert fw["reroutes"][0]["name"] == "FCA025:ZNY_TO_TNCM_TQPF" and ["UNKN", "TQPF", "OPAUL L461 TRNKY"] in fw["reroutes"][0]["routes"], fw["reroutes"]
assert [(a["name"], a["airports"]) for a in fw["areas"]] == [("0_MCO", ["MCO"])], ("the AFP was purged", fw["areas"])
g = fw["programs"][0]
assert (g["kind"], g["element"], g["rates"][1]) == ("GDP", "SFO", [9, 9, 9, 9]), g
assert [s[1] for s in fw["slots"]] == ["QXE2284", "QXE2247", "SKW3779"] and fw["slots"][0][4] == T("2026-12-20T22:46:00"), fw["slots"]
assert list(fw["captured"]) == ["THY6088"] and list(fw["captured"]["THY6088"]) == ["CZY_AVOIDANCE"], fw["captured"]
assert fw["amendments"]["AAL2760"]["status"] == "DROP", fw["amendments"]
assert [x[:2] for x in fw["rapt"]] == [["PCT", "JERES-J220"], ["PCT", "JERES-J220-J49"]], fw["rapt"]
st = n.nas_snapshot()["status"]
assert len(st["tfms"]) == 6 and st["tfms"][0][:5] == ["AIM", "---", "---", "IN", "ENABLED"], st["tfms"]

n.fdps(*(lambda b, p: (b, dict(p, FDPS_DataType="AirspaceAIXM", ARTCC="ZLA")))(*nas_msg("fdps_AirspaceAIXM.xml")))
n.fdps(*(lambda b, p: (b, dict(p, FDPS_DataType="AirspaceAIXM", ARTCC="ZFW")))(*nas_msg("fdps_AirspaceAIXM_sectors.xml")))
n.fdps(nas_msg("fdps_ERGMP.xml")[0], {"FDPS_DataType": "ERGMP"})
n.fdps(nas_msg("fdps_STATUS.xml")[0], {"FDPS_DataType": "STATUS"})
n.tais_state(nas_msg("stdds_TAIS_ST.xml")[0], "CLT")
j = n.nas_snapshot()
assert j["airspace"]["routes"] == {"ZLA": {"LAX19": "OPEN", "LAX77": "OPEN"}}, j["airspace"]["routes"]
assert j["airspace"]["sectors"]["ZFW"]["17"][:3] == ["1701", "1901", "1910"], j["airspace"]["sectors"]
assert j["status"]["hosts"]["ZJX"]["metering"] == "DOF" and j["status"]["hosts"]["ZJX"]["rvsm"] == "ON", j["status"]["hosts"]
assert j["status"]["fdps"] == [["ZAU", "HADDS Status", "connected", T("2026-12-21T04:34:34"), 82]], j["status"]["fdps"]
assert j["status"]["tais"] == {"CLT": ["normal", "0"]}, j["status"]["tais"]
NEAR.add("KMSP")
assert n.holdbar(open(os.path.join(NAS, "smes_holdbar.xml"), encoding="utf-8").read())
assert not n.holdbar(open(os.path.join(NAS, "smes_holdbar.xml"), encoding="utf-8").read().replace("KMSP", "KSFO")), "far away"
assert n.nas_snapshot()["holdbars"] == {"KMSP": {"1": [0, 1, 2, 3, 4, 5, 6, 7, 89]}}, n.nas_snapshot()["holdbars"]
# kept across a restart: what the FAA sends seldom comes back from the saved state
import tempfile as _tf
sp = os.path.join(_tf.mkdtemp(), "swim.json")
n.meter = m.meter; n.meter_ap = m.meter_ap
n.save(sp)
n2 = swim.Swim(aps, lambda: (35.4, -97.6), logs.append)
n2.near_airport = n.near_airport
n2.load(sp)
j1, j2 = n.nas_snapshot(), n2.nas_snapshot()
for sec, k in (("tfdm", "airports"), ("tfdm", "restrictions"), ("tfdm", "flights"), ("flow", "advisories"), ("flow", "programs"), ("flow", "reroutes"), ("airspace", "routes"), ("airspace", "sectors")):
    assert j1[sec][k] == j2[sec][k], (sec, k, j1[sec][k], j2[sec][k])
swim.time.time = lambda: T("2026-12-19T07:00:00")   # the TBFM fixtures' morning
assert n2.meter_snapshot()["airports"] == {"KDFW": mj["airports"]["KDFW"]}, ("TBFM airports kept", n2.meter_snapshot()["airports"])
assert swim.nas.duration("PT1H30M15S") == 5415 and swim.nas.duration("") is None
swim.time.time = lambda: T("2026-12-19T07:00:00")

# TFDM and TBFM: counted by kind, examples kept
import tempfile
z = swim.Swim(aps, lambda: (35.4, -97.6), logs.append, samples=tempfile.mkdtemp())
z.sampled("TBFM", '<?xml version="1.0"?><ns2:tbfmMeteringPublication xmlns:ns2="x"><tma/></ns2:tbfmMeteringPublication>', {"DATA_CAT": "air", "DATA_GROUP": "flt", "ARTCC": "ZFW"})
z.sampled("TFDM", " ", {"MESSAGE_TYPE": "Heartbeat", "AERODROME": "KDAY"})
assert z.kinds == {"TBFM": {"air-flt": 1}, "TBFM from": {"ZFW": 1}, "TFDM": {"Heartbeat": 1}, "TFDM from": {"KDAY": 1}}, z.kinds
assert os.listdir(z.samples) == ["tbfm_air-flt_1.xml"], ("no heartbeat kept", os.listdir(z.samples))
print(f"swim tests passed ({len(aps)} airports)")
