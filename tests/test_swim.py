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

# a landing reported by surface movement, with its runway
s.stdds(read("smes.xml"), {"mex": "SMES"})
ev = s.snapshot()["events"]
assert len(ev) == 1, ev
e = ev[0]
assert e[:6] == ["KOKC", "A", "AAL2441", "ac7e09", "A321", "17R"], e
assert e[6] == T("2026-12-19T06:22:48") and e[7] == "KSAN" and e[8] == "SMES", e

# the same landing in a flight plan merges into the event and keeps the runway
s.add_event("KOKC", "A", "AAL2441", "", "", "", T("2026-12-19T06:23:00"), "KSAN", "FDPS")
ev = s.snapshot()["events"]
assert len(ev) == 1 and ev[0][5] == "17R" and ev[0][8] == "SMES", ev

# tower departure events
s.stdds("<tdes><acid>RPA3511</acid><airport>TUL</airport><runway>36R</runway><departureTime>2026-12-19T06:30:00Z</departureTime><destination>KORD</destination></tdes>", {"mex": "TDES"})
ev = {(e[0], e[1], e[2]): e for e in s.snapshot()["events"]}
assert ("KTUL", "D", "RPA3511") in ev and ev[("KTUL", "D", "RPA3511")][5] == "36R", ev

# the digital ATIS (it comes in the TDES feed) and runway visual range
s.stdds(read("datis.xml"), {"mex": "TDES", "msgType": "DD"})
s.stdds(read("rvr.xml"), {"mex": "APDS", "msgType": "RR"})
aps_out = {a[0]: a for a in s.snapshot()["airports"]}
k = aps_out["KOKC"]
assert k[1] == "B" and k[3].startswith("OKC ATIS INFO B 0552Z. 23003KT 10SM"), k
assert k[4] == "17R 1800", "only runways below 6,000 ft: " + repr(k)
assert not any(e[2] == "" for e in s.snapshot()["events"]), "the ATIS is not a departure"

# a cancelled flight is not coming
s.fdps(read("fdps_flight.xml").replace('arrivalPoint="KOKC"', 'arrivalPoint="KTUL"').replace('fdpsFlightStatus="ACTIVE"', 'fdpsFlightStatus="CANCELLED"'), {})
assert s.snapshot()["flights"][0][8] == 2

# old ones are dropped
s.events[("KOKC", "A", "AAL2441")]["t"] -= 3 * 3600
assert len(s.snapshot()["events"]) == 1

# settings: a feed is used only when all of its settings are given
os.environ.update({"SWIM_FDPS_URL": "tcps://x:55443", "SWIM_FDPS_VPN": "FDPS", "SWIM_FDPS_USER": "u", "SWIM_FDPS_QUEUE": "q"})
assert swim.configured() == []
os.environ["SWIM_FDPS_PASSWORD"] = "p"
assert swim.configured() == ["FDPS"]
assert not logs, logs
print(f"swim tests passed ({len(aps)} airports)")
