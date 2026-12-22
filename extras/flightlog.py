"""The flight log of wasm1090-extras: a searchable database of the flights this
receiver heard and of the arrivals and departures the FAA reported near it.

Three tables in STATE/flightlog.db (SQLite):

  flights  one row per flight heard: a stretch of reception with gaps under
           20 minutes and one callsign, as in history/<xx>.json, with the
           aircraft, its route, the altitudes, the top speed, how near it came
           and what was notable about it
  moves    one row per arrival (A), departure (D) or go-around (G) at an airport
           near the receiver, with the runway: from FAA SWIM (swim.py), and the
           go-arounds from approach.py
  info     what an airport's board showed besides: its ATIS, runway configuration,
           runway visual range and FAA delays, one row for each change (an empty
           one when it ended)

The service's main loop is the only writer, once a minute. Searches are answered
as JSON on 127.0.0.1 only, which the web server passes on as extras/log (see
search() for the parameters, and board() for an airport's board at an earlier
time, board.html's replay); each opens the database read-only, and is stopped
after QUERY_S seconds. The page is html/log.html.
"""

import json
import os
import re
import sqlite3
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

GAP_S = 1200          # reception gap that ends a flight
MERGE_S = 1800        # reports of one arrival or departure are at most this far apart
QUERY_S = 6           # a search is stopped after this long
PAGE = 100            # rows in one answer, at most
AT_ONCE = 2           # searches running at the same time
WAITING = 8           # searches running or waiting; more are turned away
BOARD_S = 30 * 3600   # the longest stretch board() answers for
BOARD_ROWS = 5000     # and the most movements
WHY = ("military", "interesting", "pia", "helicopter", "rare", "new type", "first", "high", "fast",
       "loitering", "go-around", "diverting", "emergency")

SCHEMA = """
CREATE TABLE IF NOT EXISTS flights (id INTEGER PRIMARY KEY, hex TEXT, cs TEXT, reg TEXT, type TEXT, dep TEXT, arr TEXT,
    t0 INTEGER, t1 INTEGER, lo INTEGER, hi INTEGER, gs INTEGER, nm REAL, sq TEXT, why TEXT);
CREATE INDEX IF NOT EXISTS f_t ON flights(t0);
CREATE INDEX IF NOT EXISTS f_cs ON flights(cs, t0);
CREATE INDEX IF NOT EXISTS f_type ON flights(type, t0);
CREATE INDEX IF NOT EXISTS f_reg ON flights(reg, t0);
CREATE INDEX IF NOT EXISTS f_hex ON flights(hex, t0);
CREATE TABLE IF NOT EXISTS moves (id INTEGER PRIMARY KEY, t INTEGER, ap TEXT, kind TEXT, cs TEXT, hex TEXT, reg TEXT,
    type TEXT, rwy TEXT, other TEXT, src TEXT);
CREATE INDEX IF NOT EXISTS m_t ON moves(t);
CREATE INDEX IF NOT EXISTS m_ap ON moves(ap, t);
CREATE INDEX IF NOT EXISTS m_cs ON moves(cs, t);
CREATE INDEX IF NOT EXISTS m_type ON moves(type, t);
CREATE TABLE IF NOT EXISTS info (id INTEGER PRIMARY KEY, t INTEGER, ap TEXT, k TEXT, v TEXT);
CREATE INDEX IF NOT EXISTS i_ap ON info(ap, k, t);
"""
F_COLS = ("hex", "cs", "reg", "type", "dep", "arr", "t0", "t1", "lo", "hi", "gs", "nm", "sq", "why")
M_COLS = ("t", "ap", "kind", "cs", "hex", "reg", "type", "rwy", "other", "src")


BOARD_COLS = ("t", "kind", "cs", "hex", "reg", "type", "rwy", "other", "src")
INFO = ("atis", "rvr", "cfg", "faa")


class BadQuery(ValueError):
    pass


def notes_of(flags, desc):
    """what the aircraft database says is notable about an aircraft"""
    out = [w for i, w in enumerate(("military", "interesting", "pia")) if (flags or "")[i:i + 1] == "1"]
    return out + (["helicopter"] if (desc or "")[:1] == "H" else [])


def same_atis(a, b):
    """two [letters, time, text] as JSON alike but for the time (after a restart)"""
    if not a or not b:
        return False
    a, b = json.loads(a), json.loads(b)
    return a[0] == b[0] and a[2] == b[2]


class FlightLog:
    def __init__(self, path, days, db, dist, log):
        """db: the aircraft database (lookup(hex), types); dist(lat, lon): nm from the receiver, or None"""
        self.path, self.days, self.db, self.dist, self.log = path, days, db, dist, log
        self.con = sqlite3.connect(path)
        self.con.execute("PRAGMA journal_mode=WAL")   # searches go on while a minute's rows are written
        self.con.execute("PRAGMA synchronous=NORMAL")
        self.con.executescript(SCHEMA)
        self.open = {}        # hex -> the flight being heard, a dict of F_COLS with "id" once stored
        self.pending = {}     # hex -> (time, notes) for a flight not begun yet
        self.closed = []      # flights that ended since the last flush
        self.moved = {}       # (airport, kind, callsign) -> (row id, what was stored)
        self.around = []      # go-arounds since the last flush
        self.info = self.last_info()   # (airport, INFO) -> what was stored last
        self.pruned = 0
        self.flushing = False
        self.resume(time.time())

    # ---- writing: from the service's main loop only ------------------------------------------
    def resume(self, now):
        """flights still in the air at a restart go on in the same row"""
        for row in self.con.execute(f"SELECT id, {', '.join(F_COLS)} FROM flights WHERE t0 > ? AND t1 > ? ORDER BY t0", (now - 2 * 86400, now - GAP_S)):
            f = dict(zip(("id",) + F_COLS, row))
            f["why"] = set(f["why"].split(",")) - {""}
            f["dirty"], f["em"] = False, 0
            self.open[f["hex"]] = f

    def new(self, hexid, flight, t):
        reg, typ, flags, desc = self.db.lookup(hexid)
        f = {"id": None, "hex": hexid, "cs": flight, "reg": reg, "type": typ, "dep": "", "arr": "", "t0": round(t), "t1": round(t),
             "lo": None, "hi": None, "gs": None, "nm": None, "sq": "", "why": set(notes_of(flags, desc)), "dirty": True, "em": 0}
        when, why = self.pending.pop(hexid, (0, ()))
        if t - when < 120:
            f["why"] |= set(why)
        return f

    def note(self, a, flight, t):
        """an aircraft from aircraft.json, heard just now"""
        hexid = a["hex"]
        if hexid.startswith("~"):
            return
        f = self.open.get(hexid)
        if f is None or t - f["t1"] > GAP_S or (flight and f["cs"] and flight != f["cs"]):
            if f:
                self.closed.append(f)
            f = self.open[hexid] = self.new(hexid, flight, t)
        f["t1"], f["dirty"] = round(t), True
        if flight:
            f["cs"] = flight
        alt = a.get("alt_baro")
        alt = 0 if alt == "ground" else alt if isinstance(alt, (int, float)) else None
        if alt is not None:
            f["lo"] = alt if f["lo"] is None else min(f["lo"], alt)
            f["hi"] = alt if f["hi"] is None else max(f["hi"], alt)
        gs = a.get("gs")
        if isinstance(gs, (int, float)):
            f["gs"] = max(f["gs"] or 0, round(gs))
        if a.get("lat") is not None and a.get("lon") is not None and a.get("seen_pos", 99) < 2:
            d = self.dist(a["lat"], a["lon"])
            if d is not None and (f["nm"] is None or d < f["nm"]):
                f["nm"] = round(d, 1)
        sq = a.get("squawk") or ""
        if sq in ("7500", "7600", "7700"):
            f["em"] += 1
            if f["em"] == 3:      # not one bad decode
                f["sq"] = sq
                f["why"].add("emergency")
        elif sq and "emergency" not in f["why"]:
            f["sq"], f["em"] = sq, 0

    def mark(self, hexid, why, t):
        """something notable about an aircraft: on its flight, or on the one about to begin"""
        if not re.fullmatch(r"[0-9a-f]{6}", hexid):
            return
        f = self.open.get(hexid)
        if f and t - f["t1"] <= GAP_S:
            if not set(why) <= f["why"]:
                f["why"] |= set(why)
                f["dirty"] = True
        else:
            self.pending[hexid] = (t, tuple(self.pending.get(hexid, (0, ()))[1]) + tuple(why))

    def went_around(self, hexid, flight, ap, rwy, t):
        reg, typ = self.db.lookup(hexid)[:2]
        self.around.append((round(t), ap, "G", flight or reg or hexid, hexid, reg, typ, rwy, "", "ADS-B"))

    def route(self, f, plans):
        """the FAA flight plan's route; a new destination while it flies is the one kept"""
        p = plans.get(f["cs"]) if f["cs"] else None
        if not p or not p.get("from"):
            return
        if not f["dep"]:
            f["dep"], f["arr"], f["dirty"] = p["from"], p.get("to", ""), True
        elif f["dep"] == p["from"] and p.get("to") and p["to"] != f["arr"]:
            f["arr"], f["dirty"] = p["to"], True

    def store(self, f):
        row = [",".join(sorted(f["why"])) if c == "why" else f[c] for c in F_COLS]
        if f["id"] is None:
            if not (f["cs"] or f["type"]) and f["t1"] - f["t0"] < 60:
                return   # a junk decode, so far
            f["id"] = self.con.execute(f"INSERT INTO flights ({', '.join(F_COLS)}) VALUES ({', '.join('?' * len(F_COLS))})", row).lastrowid
        else:
            self.con.execute(f"UPDATE flights SET {', '.join(c + '=?' for c in F_COLS)} WHERE id=?", row + [f["id"]])
        f["dirty"] = False

    def store_moves(self, events):
        for e in events:
            key = (e["ap"], e["kind"], e["cs"])
            was = self.moved.get(key)
            now = (round(e["t"]), e["hex"], e["type"], e["rwy"], e["other"], e["src"])
            if was and was[1] == now:
                continue
            rid = was[0] if was and abs(was[1][0] - now[0]) < MERGE_S else None
            if rid is None:   # stored already: before a restart, or the FAA goes back and forth between two plans of one callsign
                r = self.con.execute("SELECT id FROM moves WHERE cs=? AND ap=? AND kind=? AND t BETWEEN ? AND ?",
                                     (e["cs"], e["ap"], e["kind"], now[0] - MERGE_S, now[0] + MERGE_S)).fetchone()
                rid = r[0] if r else None
            reg, typ = self.db.lookup(e["hex"])[:2] if e["hex"] else ("", "")
            row = (now[0], e["ap"], e["kind"], e["cs"], e["hex"], reg, e["type"] or typ, e["rwy"], e["other"], e["src"])
            if rid is None:
                rid = self.con.execute(f"INSERT INTO moves ({', '.join(M_COLS)}) VALUES ({', '.join('?' * len(M_COLS))})", row).lastrowid
            else:
                self.con.execute(f"UPDATE moves SET {', '.join(c + '=?' for c in M_COLS)} WHERE id=?", row + (rid,))
            self.moved[key] = (rid, now)

    def last_info(self):
        return {(ap, k): v for ap, k, v in self.con.execute("SELECT ap, k, v FROM info WHERE id IN (SELECT max(id) FROM info GROUP BY ap, k)") if v}

    def store_info(self, info, now):
        new = {(ap, k): v for k, by_ap in info.items() for ap, v in by_ap.items()}
        for key in sorted(set(new) | {key for key in self.info if key[1] in info}):
            v = new.get(key, "")
            if v == self.info.get(key, "") or (key[1] == "atis" and same_atis(v, self.info.get(key, ""))):
                continue
            self.con.execute("INSERT INTO info (t, ap, k, v) VALUES (?,?,?,?)", (round(now),) + key + (v,))
            self.info[key] = v

    def flush(self, plans=None, events=(), info=()):
        """a minute's changes, in one transaction. plans: {callsign: FAA flight plan}; events:
        swim.py's arrivals and departures; info: {one of INFO: {airport: text}} as it is now,
        without those not known (yet)"""
        if self.flushing:     # stopped in the middle of one
            return
        self.flushing = True
        now, fresh = time.time(), [f for f in self.closed + list(self.open.values()) if f["id"] is None]
        try:
            with self.con:
                for f in self.closed + list(self.open.values()):
                    if f["dirty"]:
                        self.route(f, plans or {})
                        self.store(f)
                self.store_moves(events)
                self.con.executemany(f"INSERT INTO moves ({', '.join(M_COLS)}) VALUES ({', '.join('?' * len(M_COLS))})", self.around)
                self.store_info(dict(info), now)
                if now - self.pruned > 3600:
                    self.pruned = now
                    cut = now - self.days * 86400
                    self.con.execute("DELETE FROM flights WHERE t0 < ?", (cut,))
                    self.con.execute("DELETE FROM moves WHERE t < ?", (cut,))
                    # (the last before then still holds at the start of what is kept)
                    self.con.execute("DELETE FROM info WHERE t < ? AND id NOT IN (SELECT max(id) FROM info WHERE t < ? GROUP BY ap, k)", (cut, cut))
            self.closed, self.around = [], []
            for h in [h for h, f in self.open.items() if now - f["t1"] > GAP_S]:
                del self.open[h]
            for h in [h for h, p in self.pending.items() if now - p[0] > 120]:
                del self.pending[h]
            keys = {(e["ap"], e["kind"], e["cs"]) for e in events}
            for k in [k for k in self.moved if k not in keys]:
                del self.moved[k]
        except Exception:        # nothing was stored: all of it again next time
            for f in fresh:
                f["id"] = None
            for f in self.closed + list(self.open.values()):
                f["dirty"] = True
            self.moved.clear()
            self.info = self.last_info()
            raise
        finally:
            self.flushing = False

    def import_history(self, by_hex):
        """the flights history/ already holds, once, into an empty log: {hex: [[first, last, callsign, from, to], ...]}"""
        if self.con.execute("SELECT 1 FROM flights LIMIT 1").fetchone():
            return 0
        n = 0
        with self.con:
            for hexid in sorted(by_hex):
                for t0, t1, cs, dep, arr in by_hex[hexid]:
                    f = self.new(hexid, cs, t0)
                    f.update(t1=t1, dep=dep, arr=arr)
                    self.store(f)
                    n += f["id"] is not None
        self.resume(time.time())
        return n

    # ---- searching ---------------------------------------------------------------------------
    def type_codes(self, text):
        """the type codes a search means: a code (B738), the start of some (B73), or part of a name (737, A380)"""
        types = self.db.types or {}
        if text in types:
            return [text]
        plain = re.sub(r"[^A-Z0-9]", "", text)
        codes = [c for c in types if c.startswith(plain)]
        if len(plain) >= 3:
            codes += [c for c, v in types.items() if v and plain in re.sub(r"[^A-Z0-9]", "", str(v[0]).upper())]
        return sorted(set(codes))[:400] or [text]

    def where(self, q, view):
        """the WHERE clause and its values for a search"""
        get = lambda k: (q.get(k) or [""])[0].strip().upper()[:40]
        moves = view == "moves"
        sql, val = [], []

        def num(k):
            v = get(k)
            if not v:
                return None
            if not re.fullmatch(r"\d{1,12}", v):
                raise BadQuery(k)
            return int(v)
        col = "t" if moves else "t0"
        lo, hi = num("from"), num("to")
        if lo is not None:
            sql.append(f"{col} >= ?"); val.append(lo)
        if hi is not None:
            sql.append(f"{col} < ?"); val.append(hi)
        cs = re.sub(r"[^A-Z0-9*]", "", get("cs"))
        if cs:   # AAL: all of an airline's; AAL12: that flight; AAL12*: those that start so
            if cs.isalpha() or cs.endswith("*"):
                sql.append("cs GLOB ?"); val.append(cs.replace("*", "") + "*")
            else:
                sql.append("cs = ?"); val.append(cs.replace("*", ""))
        ac = re.sub(r"[^A-Z0-9-]", "", get("ac"))
        if ac:   # a registration, or the start of one, or a hex address
            if re.fullmatch(r"[0-9A-F]{6}", ac):
                sql.append("(hex = ? OR reg = ?)"); val += [ac.lower(), ac]
            else:
                sql.append("reg GLOB ?"); val.append(ac + "*")
        typ = re.sub(r"[^A-Z0-9 /-]", "", get("type"))
        if typ:
            codes = self.type_codes(typ)
            sql.append(f"type IN ({','.join('?' * len(codes))})"); val += codes
        ap = re.sub(r"[^A-Z0-9]", "", get("ap"))
        if ap:
            aps = [ap] + (["K" + ap, "P" + ap, "C" + ap] if len(ap) == 3 else [])
            marks = ",".join("?" * len(aps))
            sql.append(f"ap IN ({marks})" if moves else f"(dep IN ({marks}) OR arr IN ({marks}))")
            val += aps if moves else aps * 2
        if moves:
            kind = get("kind")
            if kind:
                if kind not in ("A", "D", "G"):
                    raise BadQuery("kind")
                sql.append("kind = ?"); val.append(kind)
            rwy = re.sub(r"[^A-Z0-9]", "", get("rwy"))
            if rwy:
                sql.append("rwy = ?"); val.append(rwy)
        else:
            why = get("why").lower()
            if why:
                if why not in WHY:
                    raise BadQuery("why")
                sql.append("(',' || why || ',') LIKE ?"); val.append(f"%,{why},%")
        return " WHERE " + " AND ".join(sql) if sql else "", val

    def search(self, query):
        """extras/log?...: the newest flights or movements that match.

        view    flights (default): heard here; moves: arrivals, departures and go-arounds
        from, to  Unix times; cs a callsign or the start of one; ac a registration or hex address;
        type    a type code, the start of one, or part of a name; ap an airport
        kind, rwy  moves only: A, D or G; the runway;  why  flights only: one of WHY
        offset, limit;  stats=1  counts by type, airline, airport, runway and day; tz minutes
                west of UTC, for the days
        """
        q = parse_qs(query[:2000], max_num_fields=30)
        one = lambda k, d: (q.get(k) or [d])[0]
        view = one("view", "flights")
        if view == "board":
            return self.board(one("ap", ""), one("from", ""), one("to", ""))
        if view not in ("flights", "moves"):
            raise BadQuery("view")
        try:
            offset, limit = max(0, min(100000, int(one("offset", "0")))), max(1, min(PAGE, int(one("limit", str(PAGE)))))
            tz = max(-900, min(900, int(one("tz", "0"))))
        except ValueError:
            raise BadQuery("a number") from None
        where, val = self.where(q, view)
        moves = view == "moves"
        table, col = ("moves", "t") if moves else ("flights", "t0")
        out = {"view": view, "days": self.days}
        con = self.reader()
        try:
            cols = M_COLS if moves else F_COLS
            out["since"] = con.execute(f"SELECT min({col}) FROM {table}").fetchone()[0]
            out["cols"] = list(cols) + ([] if moves else ["off", "offrwy", "on", "onrwy"])
            rows = [list(r) for r in con.execute(f"SELECT {', '.join(cols)} FROM {table}{where} ORDER BY {col} DESC, id DESC LIMIT ? OFFSET ?", val + [limit, offset])]
            if not moves:
                for r in rows:
                    r += self.times(con, dict(zip(F_COLS, r)))
            out["rows"] = rows
            codes = {r[cols.index("type")] for r in rows}
            if one("stats", "") == "1":
                out["total"] = con.execute(f"SELECT count(*) FROM {table}{where}", val).fetchone()[0]
                out["stats"] = self.stats(con, table, col, where, val, tz)
                codes |= {k for k, _ in out["stats"]["type"]}
            types = self.db.types or {}
            out["types"] = {c: types[c][0] for c in codes if types.get(c) and types[c][0]}
        except sqlite3.OperationalError as e:
            if "interrupt" not in str(e):
                raise
            if "rows" not in out:
                raise TimeoutError from None
            out["slow"] = True     # the rows, without all the counts
            out.setdefault("types", {})
        finally:
            con.close()
        return out

    def reader(self):
        con = sqlite3.connect("file:" + self.path.replace("?", "%3f").replace("#", "%23") + "?mode=ro", uri=True, timeout=2)
        end = time.monotonic() + QUERY_S
        con.set_progress_handler(lambda: time.monotonic() > end, 20000)
        return con

    def board(self, ap, lo, hi):
        """extras/log?view=board&ap=KDFW&from=...&to=...: all an airport's board needs to show any
        moment from one Unix time to another: every movement, oldest first, and the ATIS, runway
        configuration, visual range and FAA delays with when each began (the ones in force at the start too)"""
        ap = ap.strip().upper()
        if not re.fullmatch(r"[A-Z0-9]{2,8}", ap):
            raise BadQuery("ap")
        if not (re.fullmatch(r"\d{1,12}", lo) and re.fullmatch(r"\d{1,12}", hi)) or not 0 < int(hi) - int(lo) <= BOARD_S:
            raise BadQuery("from and to")
        lo, hi = int(lo), int(hi)
        con = self.reader()
        try:
            rows = [list(r) for r in con.execute(f"SELECT {', '.join(BOARD_COLS)} FROM moves WHERE ap=? AND t >= ? AND t < ? ORDER BY t, id LIMIT ?", (ap, lo, hi, BOARD_ROWS))]
            info = []
            for k in INFO:
                r = con.execute("SELECT t, k, v FROM info WHERE ap=? AND k=? AND t < ? ORDER BY t DESC, id DESC LIMIT 1", (ap, k, lo)).fetchone()
                info += ([list(r)] if r else []) + [list(r) for r in con.execute(
                    "SELECT t, k, v FROM info WHERE ap=? AND k=? AND t >= ? AND t < ? ORDER BY t, id LIMIT 3000", (ap, k, lo, hi))]
            since = con.execute("SELECT min(t) FROM moves").fetchone()[0]
            since_info = con.execute("SELECT t FROM info ORDER BY id LIMIT 1").fetchone()
        except sqlite3.OperationalError as e:
            if "interrupt" not in str(e):
                raise
            raise TimeoutError from None
        finally:
            con.close()
        types = self.db.types or {}
        return {"view": "board", "ap": ap, "from": lo, "to": hi, "days": self.days, "since": since, "since_info": since_info[0] if since_info else None,
                "cols": BOARD_COLS, "rows": rows, "info": info, "types": {r[5]: types[r[5]][0] for r in rows if types.get(r[5]) and types[r[5]][0]}}

    @staticmethod
    def times(con, f):
        """when and from which runway a flight heard here took off and landed, as the FAA reported it"""
        out = []
        for kind, ap, lo, hi, order in (("D", f["dep"], f["t0"] - 14 * 3600, f["t1"] + 600, "DESC"), ("A", f["arr"], f["t0"] - 600, f["t1"] + 14 * 3600, "ASC")):
            r = con.execute(f"SELECT t, rwy FROM moves WHERE cs=? AND t BETWEEN ? AND ? AND ap=? AND kind=? ORDER BY t {order} LIMIT 1",
                            (f["cs"], lo, hi, ap, kind)).fetchone() if f["cs"] and ap else None
            out += list(r) if r else [0, ""]
        return out

    @staticmethod
    def stats(con, table, col, where, val, tz):
        more = where + (" AND " if where else " WHERE ")
        top = lambda expr, cond: [list(r) for r in con.execute(
            f"SELECT {expr} AS k, count(*) AS n FROM {table}{more}{cond} GROUP BY k ORDER BY n DESC, k LIMIT 12", val)]
        out = {"day": [list(r) for r in con.execute(
            f"SELECT ({col} - ?) / 86400 AS d, count(*) FROM {table}{where} GROUP BY d ORDER BY d DESC LIMIT 366", [tz * 60] + val)][::-1]}
        out["type"] = top("type", "type != ''")
        out["airline"] = top("substr(cs, 1, 3)", "cs GLOB '[A-Z][A-Z][A-Z][0-9]*'")
        if table == "moves":
            out["airport"] = top("ap", "ap != ''")
            out["runway"] = top("ap || ' ' || rwy", "rwy != ''")
        else:
            out["route"] = top("dep || ' - ' || arr", "dep != '' AND arr != ''")
        return out

    # ---- the answers over HTTP ---------------------------------------------------------------
    def serve(self, port):
        """answers searches on 127.0.0.1:port, for the web server to pass on; returns the server"""
        slots, line = threading.BoundedSemaphore(AT_ONCE), threading.BoundedSemaphore(WAITING)
        book = self

        class Handler(BaseHTTPRequestHandler):
            timeout = 10
            server_version, sys_version = "wasm1090-extras", ""

            def reply(self, code, obj):
                body = json.dumps(obj, separators=(",", ":")).encode()
                self.send_response(code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                u = urlsplit(self.path)
                if not u.path.endswith("/log"):
                    return self.reply(404, {"error": "not found"})
                if not line.acquire(blocking=False):
                    return self.reply(503, {"error": "busy, try again"})
                try:
                    with slots:
                        code, obj = 200, book.search(u.query)
                except BadQuery as e:
                    code, obj = 400, {"error": f"not understood: {e}"}
                except ValueError:
                    code, obj = 400, {"error": "not understood"}
                except TimeoutError:
                    code, obj = 503, {"error": "that search takes too long: try fewer days"}
                except Exception as e:
                    book.log("flight log search:", e)
                    code, obj = 500, {"error": "the search failed"}
                finally:
                    line.release()
                self.reply(code, obj)

            def log_message(self, *a):
                pass

        srv = ThreadingHTTPServer(("127.0.0.1", port), Handler)
        srv.daemon_threads = True
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        return srv
