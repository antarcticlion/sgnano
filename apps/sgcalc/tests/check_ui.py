#!/usr/bin/env python3
"""Check the host UI snapshots produced by tests/host_ui."""
import glob
import os
import sys
import zipfile

def fail(msg):
    print("FAIL:", msg)
    raise SystemExit(1)

def main():
    snaps = sorted(glob.glob("build/ui/*.txt"))
    if len(snaps) < 20:
        fail("not enough screen snapshots")
    texts = [open(p, encoding="utf-8").read() for p in snaps]
    joined = "\n".join(texts)
    for needle in ["1 File", "A1:", "READY", "GRAPH  BAR", "SAVE AS", "BOOK1.ods",
                   "1 ヘ ル プ", "5 移 動", "12 操 作"]:
        if needle not in joined:
            fail("missing %r in UI snapshots" % needle)
    if not os.path.exists("BOOK1.ods"):
        fail("BOOK1.ods was not saved")
    with zipfile.ZipFile("BOOK1.ods") as z:
        if "content.xml" not in z.namelist():
            fail("BOOK1.ods has no content.xml")
    print("UI OK:", len(snaps), "snapshots")

if __name__ == "__main__":
    main()
