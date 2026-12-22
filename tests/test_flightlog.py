#!/usr/bin/env python3
"""Tests for extras/flightlog.py: what goes in the flight log, and its searches.
python3 tests/test_flightlog.py"""
import json
import os
import sqlite3
import sys
import tempfile
import time
import urllib.error
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "extras"))
import flightlog  # noqa: E402


class DB:
    types = {"A388": ["AIRBUS A-380-800", "L4J", "H"], "B738": ["BOEING 737-800", "L2J", "M"], "B739": ["BOEING 737-900", "L2J", "M"], "EC35": ["EC-135", "H2T", "L"]}
    ac = {"a00001": ("N101AA", "B738", "00", "L2J"), "a00002": ("N102AA", "B739", "00", "L2J"), "896001": ("A6-EDA", "A388", "00", "L4J"), "ae0001": ("05-1", "EC35", "10", "H2T")}

    def lookup(self, h):
        return self.ac.get(h, ("", "", "", ""))


msgs = []
path = os.path.join(tempfile.mkdtemp(prefix="flightlog-test-"), "flightlog.db")
make = lambda: flightlog.FlightLog(path, 30, DB(), lambda la, lo: abs(la - 35) * 60, lambda *a: msgs.append(a))
T = time.time() - 6000   # everything happens in the last hour and a half


class Clock:      # the module's clock, moved along with the made-up reports
    t = T
    monotonic = staticmethod(time.monotonic)
    time = staticmethod(lambda: Clock.t)


flightlog.time = Clock
b = make()
rows = lambda q="": b.search(q)["rows"]
col = lambda r, k, view="flights": r[(b.search("view=" + view + "&limit=1")["cols"]).index(k)]

plans = {"AAL12": {"from": "KDFW", "to": "KORD"}}
for i in range(5):
    b.note({"hex": "a00001", "alt_baro": 5000 + 1000 * i, "gs": 300 + i, "lat": 36 - 0.1 * i, "lon": -97, "seen_pos": 0.5, "squawk": "1200"}, "AAL12", T + i)
b.note({"hex": "~a0001", "lat": 35, "lon": -97}, "X", T)          # not a real address
b.note({"hex": "aaaaaa"}, "", T)                                   # one junk decode
b.mark("ae0001", ["loitering"], T); b.note({"hex": "ae0001", "alt_baro": "ground"}, "", T + 1)   # noted just before it began
ev = [{"ap": "KDFW", "kind": "D", "cs": "AAL12", "hex": "a00001", "type": "", "rwy": "", "t": T - 600, "other": "KORD", "src": "FDPS"}]
b.flush(plans, ev)
r = rows("cs=AAL12")
assert len(r) == 1 and len(rows()) == 2, rows()
r = r[0]
assert [col(r, k) for k in ("reg", "type", "dep", "arr", "lo", "hi", "gs", "nm", "sq")] == ["N101AA", "B738", "KDFW", "KORD", 5000, 9000, 304, 36.0, "1200"], r
assert col(r, "off") == round(T - 600) and col(r, "offrwy") == "" and col(r, "on") == 0, r
assert set(col(rows("why=military")[0], "why").split(",")) == {"military", "helicopter", "loitering"}

# the same flight goes on in its row; its runway comes later; the FAA sends it elsewhere
Clock.t = T + 601
b.note({"hex": "a00001", "alt_baro": 12000}, "", T + 600)
b.mark("a00001", ["diverting"], T + 601)
plans["AAL12"]["to"] = "KMSP"
ev[0] = dict(ev[0], rwy="17R", t=T - 590, src="SMES")
ev.append({"ap": "KMSP", "kind": "A", "cs": "AAL12", "hex": "a00001", "type": "B738", "rwy": "30L", "t": T + 700, "other": "KDFW", "src": "SMES"})
b.flush(plans, ev); b.flush(plans, ev)
r = rows("cs=AAL12")
assert len(r) == 1 and len(rows("view=moves")) == 2, "nothing stored twice"
assert [col(r[0], k) for k in ("arr", "hi", "why", "offrwy", "onrwy")] == ["KMSP", 12000, "diverting", "17R", "30L"], r

# two plans of one callsign, hours apart, reported in turn: two movements, not one more each time
two = [[{"ap": "KTOP", "kind": "D", "cs": "N220FS", "hex": "", "type": "", "rwy": "", "t": t, "other": "KBTF", "src": "FDPS"}] for t in (T - 9000, T - 600)]
for i in range(6):
    b.flush(plans, ev + two[i % 2])
assert len(rows("view=moves&cs=N220FS")) == 2, rows("view=moves&cs=N220FS")
b.con.execute("DELETE FROM moves WHERE cs='N220FS'"); b.con.commit()

# a restart carries both on
Clock.t = T + 1300
b.con.close(); b = make()
b.note({"hex": "a00001"}, "AAL12", T + 1300)
b.flush(plans, ev)
assert len(rows("cs=AAL12")) == 1 and col(rows("cs=AAL12")[0], "why") == "diverting", rows()
assert len(rows("view=moves")) == 2, "movements found again after a restart"
n = len(rows())
# another callsign, or 20 minutes of silence, is another flight; one bad emergency decode is not an emergency
b.note({"hex": "a00001", "squawk": "7700"}, "AAL13", T + 1400)
for i in range(4):
    b.note({"hex": "a00001", "squawk": "7600"}, "AAL14", T + 4000 + i)
b.note({"hex": "896001"}, "UAE5K", T + 4100); b.note({"hex": "a00002"}, "AAL120", T + 4100)
Clock.t = T + 4200
b.went_around("a00002", "AAL120", "KDFW", "17C", T + 4200)
b.flush(plans, ev)
assert len(rows()) == n + 4, rows()
assert [col(x, "cs") for x in rows("why=emergency")] == ["AAL14"] and col(rows("why=emergency")[0], "sq") == "7600"

# searches
flights = lambda q: sorted({col(x, "cs") for x in rows(q)})
assert flights("cs=aal") == ["AAL12", "AAL120", "AAL13", "AAL14"] and flights("cs=AAL12*") == ["AAL12", "AAL120"] and flights("cs=AAL12") == ["AAL12"]
assert flights("type=a380") == ["UAE5K"] and flights("type=737") == ["AAL12", "AAL120", "AAL13", "AAL14"] and flights("type=B739") == ["AAL120"] and flights("type=B73") == flights("type=737")
assert flights("type=ZZZZ") == [] and flights("ac=896001") == ["UAE5K"] and flights("ac=a6-e") == ["UAE5K"] and flights("ac=N102AA") == ["AAL120"]
assert flights("ap=MSP") == flights("ap=KMSP") == ["AAL12"] and flights(f"from={round(T + 4050)}") == ["AAL120", "UAE5K"] and "AAL120" not in flights(f"to={round(T + 4050)}")
mv = lambda q: [[col(x, k, "moves") for k in ("ap", "kind", "cs", "rwy")] for x in rows("view=moves&" + q)]
assert mv("rwy=17C&ap=DFW") == [["KDFW", "G", "AAL120", "17C"]] and mv("kind=A") == [["KMSP", "A", "AAL12", "30L"]] and len(mv("ap=KDFW")) == 2
got = b.search("view=moves&stats=1")
assert got["total"] == 3 and ["KDFW", 2] in got["stats"]["airport"] and ["KDFW 17R", 1] in got["stats"]["runway"] and got["stats"]["airline"] == [["AAL", 3]], got
got = b.search("stats=1&limit=1")
assert len(got["rows"]) == 1 and got["total"] == len(rows()) and got["stats"]["route"][0][0] == "KDFW - KMSP" and sum(c for _, c in got["stats"]["day"]) == got["total"], got
assert got["types"]["B738"] == "BOEING 737-800" and got["since"] <= T + 1
assert rows("offset=1&limit=1") == rows()[1:2]
for bad in ("view=x", "from=abc", "why=nothing", "view=moves&kind=Q", "limit=x"):
    try:
        b.search(bad); raise SystemExit("accepted: " + bad)
    except flightlog.BadQuery:
        pass
assert rows("cs='%20OR%201=1--") == [], "nothing typed gets into the SQL"

# over HTTP, on this machine only
srv = b.serve(0)
url = f"http://127.0.0.1:{srv.server_address[1]}"
assert srv.server_address[0] == "127.0.0.1"
j = json.load(urllib.request.urlopen(url + "/wasm1090/extras/log?cs=UAE"))
assert len(j["rows"]) == 1 and j["days"] == 30, j
for u, want in (("/log?view=x", 400), ("/etc/passwd", 404)):
    try:
        urllib.request.urlopen(url + u); raise SystemExit("answered: " + u)
    except urllib.error.HTTPError as e:
        assert e.code == want, (u, e.code)
was, flightlog.QUERY_S = flightlog.QUERY_S, -1
b.con.executemany("INSERT INTO flights (hex, cs, t0, t1, why) VALUES (?,?,?,?,'')", [("abc", "ZZ%d" % i, 1, 2) for i in range(60000)]); b.con.commit()
try:
    b.search("why=high"); raise SystemExit("a slow search was not stopped")
except TimeoutError:
    pass
flightlog.QUERY_S = was

# old rows go; a write that fails is tried again whole
b.pruned = 0; b.flush(plans, ev)
assert b.con.execute("SELECT count(*) FROM flights WHERE t0 < 10").fetchone()[0] == 0
Clock.t = T + 5000
b.note({"hex": "a00002"}, "AAL77", T + 5000)
real, b.store_moves = b.store_moves, lambda e: (_ for _ in ()).throw(sqlite3.OperationalError("disk full"))
try:
    b.flush(plans, ev); raise SystemExit("no error")
except sqlite3.OperationalError:
    pass
b.store_moves = real
assert flights("cs=AAL77") == []
b.flush(plans, ev)
assert flights("cs=AAL77") == ["AAL77"] and len(rows("view=moves")) == 3

# an airport's board over a stretch of time: every movement, and the ATIS and so on with each change
A1, A2 = json.dumps(["A", T, "DFW ATIS A"]), json.dumps(["B", T, "DFW ATIS B"])
info = lambda at, i: (setattr(Clock, "t", at), b.flush(plans, ev, i))
info(T + 5000, {"atis": {"KDFW": A1, "KDAL": A1}, "cfg": {"KDFW": "Arr 17C"}})
info(T + 5060, {"atis": {"KDFW": A1, "KDAL": A1}, "cfg": {"KDFW": "Arr 17C"}, "faa": {"KDFW": "[]"}})   # nothing new but the delays
info(T + 5090, {"atis": {"KDFW": A1.replace(str(T), str(T + 60)), "KDAL": A1}})   # the same ATIS sent again
info(T + 5120, {})                                                          # not known just now: no change
b.con.close(); b = make()                                                   # nor by a restart
info(T + 5180, {"atis": {"KDFW": A2, "KDAL": A1}, "cfg": {}, "faa": {"KDFW": "[]"}})
board = lambda ap, lo, hi: b.search(f"view=board&ap={ap}&from={round(lo)}&to={round(hi)}")
j = board("kdfw", T - 3600, T + 6000)
assert [r[:3] for r in j["rows"]] == [[round(T - 590), "D", "AAL12"], [round(T + 4200), "G", "AAL120"]] and j["cols"][6] == "rwy" and j["rows"][0][6] == "17R", j
assert sorted(j["info"]) == sorted([[round(T + 5000), "atis", A1], [round(T + 5180), "atis", A2], [round(T + 5000), "cfg", "Arr 17C"], [round(T + 5180), "cfg", ""],
                                    [round(T + 5060), "faa", "[]"]]), j["info"]
j = board("KDFW", T + 5190, T + 6000)
assert not j["rows"] and [i[1:] for i in j["info"]] == [["atis", A2], ["cfg", ""], ["faa", "[]"]], "what was in force at the start: %s" % j
assert board("KTUL", T, T + 60)["rows"] == [] and len(json.dumps(j)) < 1000
for bad in ("ap=KDFW", "ap=K'&from=1&to=2", "ap=KDFW&from=1&to=1", "ap=KDFW&from=1&to=999999", "ap=KDFW&from=x&to=2"):
    try:
        b.search("view=board&" + bad); raise SystemExit("accepted: " + bad)
    except flightlog.BadQuery:
        pass
Clock.t = T + 5200 + 30 * 86400; b.pruned = 0; b.flush()                    # pruned, but for what still holds
assert sorted(r[0] for r in b.con.execute("SELECT ap || ' ' || k FROM info")) == ["KDAL atis", "KDFW atis", "KDFW cfg", "KDFW faa"]
Clock.t = T + 5200

# what history/ holds goes in once, into an empty log
path = path + "2"
b = make()
assert b.import_history({"a00001": [[T, T + 60, "AAL1", "KDFW", "KTUL"]], "896001": [[T, T + 9, "UAE1", "", ""]]}) == 2
assert b.import_history({"a00001": [[T, T + 60, "AAL1", "KDFW", "KTUL"]]}) == 0
assert flights("ap=TUL") == ["AAL1"] and not msgs, msgs
print("flight log tests passed", flush=True)
os._exit(0)
