#!/usr/bin/env python3
"""A copy of the flight log (flightlog.db), made while the service runs, checked and
compressed; the newest few are kept. wasm1090-flightlog-backup.timer runs it each night.

    flightlog-backup.py [database] [backup folder]

To restore: extras/README.md, "Backups"."""
import glob
import gzip
import os
import shutil
import sqlite3
import sys
import time

DB = sys.argv[1] if len(sys.argv) > 1 else "/var/lib/private/wasm1090-extras/flightlog.db"
OUT = sys.argv[2] if len(sys.argv) > 2 else "/var/backups/wasm1090-extras"
KEEP = max(1, int(os.environ.get("LOG_BACKUPS") or 7))


def main():
    if not os.path.exists(DB):
        print("no flight log at", DB, "- nothing to back up")
        return
    os.umask(0o077)
    os.makedirs(OUT, exist_ok=True)
    for f in glob.glob(os.path.join(OUT, "*.tmp*")):   # left by a run that was cut off
        os.remove(f)
    raw = os.path.join(OUT, "copy.tmp")
    src, dst = sqlite3.connect("file:%s?mode=ro" % DB, uri=True, timeout=30), sqlite3.connect(raw)
    src.backup(dst)   # in one step: the state at one moment, while the service goes on writing
    dst.execute("PRAGMA journal_mode=DELETE")   # one file, without a -wal beside it
    ok = dst.execute("PRAGMA integrity_check").fetchone()[0]
    rows = [dst.execute("SELECT count(*) FROM " + t).fetchone()[0] for t in ("flights", "moves")]
    src.close()
    dst.close()
    if ok != "ok":
        sys.exit("the copy is damaged, the older backups are kept: " + ok)
    name = os.path.join(OUT, time.strftime("flightlog-%Y%m%d-%H%M%S.db.gz", time.gmtime()))
    with open(raw, "rb") as i, gzip.open(name + ".tmp", "wb", 6) as o:
        shutil.copyfileobj(i, o, 1 << 20)
    os.replace(name + ".tmp", name)
    os.remove(raw)
    for old in sorted(glob.glob(os.path.join(OUT, "flightlog-*.db.gz")))[:-KEEP]:
        os.remove(old)
    print("%s: %d flights, %d movements, %.1f MB" % (name, rows[0], rows[1], os.path.getsize(name) / 1e6))


main()
