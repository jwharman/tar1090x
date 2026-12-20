"""Tests for extras/nasr.py: placing FAA route texts on the map, from small hand-made
FAA NASR files. Run: python -I tests/test_nasr.py"""
import datetime
import os
import sys
import tempfile
import zipfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "extras"))
import nasr  # noqa: E402

FIX = """EFF_DATE,FIX_ID,LAT_DECIMAL,LONG_DECIMAL
2026/11/26,CERAH,36.30,-86.70
2026/11/26,KRSTA,36.60,-86.80
2026/11/26,JATII,36.20,-86.60
2026/11/26,BUBYY,36.10,-86.50
2026/11/26,OLSIE,37.00,-87.00
2026/11/26,ALPHA,38.00,-87.50
2026/11/26,BRAVO,39.00,-87.80
2026/11/26,CHRLI,40.00,-88.00
2026/11/26,ALPHA,10.00,10.00
2026/11/26,NYLEN,41.20,-87.60
2026/11/26,VEECK,41.50,-87.70
2026/11/26,BOONE,41.70,-87.80
2026/11/26,BAMBB,41.90,-88.00
2026/11/26,POSSM,41.95,-87.70
"""
NAV = """EFF_DATE,NAV_ID,LAT_DECIMAL,LONG_DECIMAL,MAG_VARN,MAG_VARN_HEMIS
2026/11/26,IIU,37.50,-87.20,0,E
2026/11/26,VOR,35.00,-97.00,10,E
"""
AWY = """EFF_DATE,AWY_ID,AIRWAY_STRING
2026/11/26,J99,OLSIE ALPHA BRAVO CHRLI
"""
DP = """EFF_DATE,DP_COMPUTER_CODE,ROUTE_PORTION_TYPE,ROUTE_NAME,TRANSITION_COMPUTER_CODE,POINT_SEQ,POINT
2026/11/26,KRSTA4.KRSTA,BODY,BUBYY-KRSTA,,10,BUBYY
2026/11/26,KRSTA4.KRSTA,BODY,BUBYY-KRSTA,,20,CERAH
2026/11/26,KRSTA4.KRSTA,BODY,BUBYY-KRSTA,,30,KRSTA
2026/11/26,KRSTA4.KRSTA,BODY,JATII-KRSTA,,10,JATII
2026/11/26,KRSTA4.KRSTA,BODY,JATII-KRSTA,,20,CERAH
2026/11/26,KRSTA4.KRSTA,BODY,JATII-KRSTA,,30,KRSTA
2026/11/26,KRSTA4.KRSTA,TRANSITION,OLSIE TRANSITION,KRSTA4.OLSIE,10,KRSTA
2026/11/26,KRSTA4.KRSTA,TRANSITION,OLSIE TRANSITION,KRSTA4.OLSIE,20,OLSIE
"""
STAR = """EFF_DATE,STAR_COMPUTER_CODE,ROUTE_PORTION_TYPE,ROUTE_NAME,TRANSITION_COMPUTER_CODE,POINT_SEQ,POINT
2026/11/26,VEECK.VEECK5,BODY,VEECK-BAMBB,,10,VEECK
2026/11/26,VEECK.VEECK5,BODY,VEECK-BAMBB,,20,BOONE
2026/11/26,VEECK.VEECK5,BODY,VEECK-BAMBB,,30,BAMBB
2026/11/26,VEECK.VEECK5,BODY,VEECK-POSSM,,10,VEECK
2026/11/26,VEECK.VEECK5,BODY,VEECK-POSSM,,20,BOONE
2026/11/26,VEECK.VEECK5,BODY,VEECK-POSSM,,30,POSSM
2026/11/26,VEECK.VEECK5,TRANSITION,CHRLI TRANSITION,CHRLI.VEECK5,10,CHRLI
2026/11/26,VEECK.VEECK5,TRANSITION,CHRLI TRANSITION,CHRLI.VEECK5,20,NYLEN
2026/11/26,VEECK.VEECK5,TRANSITION,CHRLI TRANSITION,CHRLI.VEECK5,30,VEECK
"""
AIRPORTS = {"KBNA": (36.12, -86.68), "KORD": (41.98, -87.90)}


def write_zip(d, kind, files):
    with zipfile.ZipFile(os.path.join(d, kind + ".zip"), "w") as z:
        for name, text in files.items():
            z.writestr(name, text)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        d = os.path.join(tmp, "2026-11-26")
        os.makedirs(d)
        write_zip(d, "FIX", {"FIX_BASE.csv": FIX})
        write_zip(d, "NAV", {"NAV_BASE.csv": NAV})
        write_zip(d, "AWY", {"AWY_BASE.csv": AWY})
        write_zip(d, "DP", {"DP_RTE.csv": DP})
        write_zip(d, "STAR", {"STAR_RTE.csv": STAR})
        n = nasr.Nasr(tmp, AIRPORTS, log=lambda *a: None)
        n.load(d)

        # a SID (only the part every runway shares), a direct leg, an airway, a STAR's
        # transition and the start its runways share, and the airports at the ends
        pts = n.resolve("KBNA.KRSTA4.OLSIE..IIU..OLSIE.J99.CHRLI.VEECK5.KORD/2241")
        names = [p[0] for p in pts]
        assert names == ["KBNA", "CERAH", "KRSTA", "OLSIE", "IIU", "OLSIE", "ALPHA", "BRAVO", "CHRLI", "NYLEN", "VEECK", "BOONE", "KORD"], names
        alpha = pts[names.index("ALPHA")]
        assert abs(alpha[1] - 38.0) < 1e-6, "of two fixes with one name, the one near the route"

        # a navaid radial and distance (magnetic, 10 degrees east variation) and a latitude/longitude
        pts = n.resolve("KBNA..VOR080060..3510N09712W")
        r = pts[1]
        assert r[0] == "VOR080060"
        assert abs(nasr.nm_between((35.0, -97.0), r[1:]) - 60) < 0.5, r
        brg = nasr.math.degrees(nasr.math.atan2(r[2] + 97.0, (r[1] - 35.0) / nasr.math.cos(nasr.math.radians(35))))
        assert 85 < brg < 95, ("090 true from 080 magnetic", brg)
        assert pts[2][0] == "3510N09712W" and abs(pts[2][1] - 35.1667) < 1e-3 and abs(pts[2][2] + 97.2) < 1e-3, pts[2]

        # a latitude/longitude written with a slash, after an unknown part ("./.")
        pts = n.resolve("KBNA./.3705N/10222W..IIU..KORD/0007")
        assert [p[0] for p in pts] == ["KBNA", "3705N10222W", "IIU", "KORD"], pts
        assert abs(pts[1][1] - 37.0833) < 1e-3 and abs(pts[1][2] + 102.3667) < 1e-3, pts[1]

        # an out-and-back: the turning point is kept, though it is far from both ends
        pts = n.resolve("KBNA./.VOR002005..KBNA")
        assert [p[0] for p in pts] == ["KBNA", "VOR002005", "KBNA"], pts

        # names it cannot place are left out; the destination is added when the text has none
        pts = n.resolve("KBNA..NOSUCH..OLSIE", dest="KORD")
        assert [p[0] for p in pts] == ["KBNA", "OLSIE", "KORD"], pts

        # nothing before the data is loaded
        assert nasr.Nasr(tmp, AIRPORTS, log=lambda *a: None).resolve("KBNA..OLSIE") == []

    # editions every 28 days from 26 November 2026
    assert nasr.edition(datetime.date(2026, 12, 20)) == datetime.date(2026, 11, 26)
    assert nasr.edition(datetime.date(2026, 12, 24)) == datetime.date(2026, 12, 24)
    assert nasr.edition(datetime.date(2026, 11, 25)) == datetime.date(2026, 10, 29)
    print("nasr tests passed")


if __name__ == "__main__":
    main()
