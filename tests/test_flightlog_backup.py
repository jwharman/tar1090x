#!/usr/bin/env python3
"""Tests for extras/flightlog-backup.py. python3 tests/test_flightlog_backup.py"""
import glob
import gzip
import os
import sqlite3
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
tool = os.path.join(here, "..", "extras", "flightlog-backup.py")
d = tempfile.mkdtemp(prefix="flightlog-backup-")
db, out = os.path.join(d, "flightlog.db"), os.path.join(d, "out")


def run():
    return subprocess.run([sys.executable, tool, db, out], env=dict(os.environ, LOG_BACKUPS="2"), capture_output=True, text=True)


kept = lambda: sorted(os.path.basename(f) for f in glob.glob(os.path.join(out, "*")))

r = run()
assert r.returncode == 0 and "nothing to back up" in r.stdout and not os.path.exists(out), r

# the service has the log open, with rows that are only in the -wal so far
live = sqlite3.connect(db)
live.execute("PRAGMA journal_mode=WAL")
live.execute("CREATE TABLE flights(id INTEGER)")
live.execute("CREATE TABLE moves(id INTEGER)")
live.executemany("INSERT INTO moves VALUES(?)", [(i,) for i in range(500)])
live.commit()
live.execute("INSERT INTO moves VALUES(999)")   # not committed: not in the copy
os.makedirs(out)
for f in ("flightlog-20200101-000000.db.gz", "flightlog-20200102-000000.db.gz", "copy.tmp", "mine.txt"):
    open(os.path.join(out, f), "w").close()
r = run()
assert r.returncode == 0 and "0 flights, 500 movements" in r.stdout, r
k = kept()
assert len(k) == 3 and k[0] == "flightlog-20200102-000000.db.gz" and k[2] == "mine.txt", k   # the newest two, and nothing else touched
back = os.path.join(d, "back.db")
with gzip.open(os.path.join(out, k[1])) as i, open(back, "wb") as o:
    o.write(i.read())
c = sqlite3.connect(back)
assert c.execute("SELECT count(*), max(id) FROM moves").fetchone() == (500, 499)
live.commit()   # the service could go on writing
live.close()

# a damaged log: an error, and the backups stay
with open(db, "wb") as f:
    f.write(b"not a database" * 500)
r = run()
assert r.returncode != 0 and set(k) <= set(kept()), (r, kept())
print("flight log backup tests passed")
