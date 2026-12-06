#!/usr/bin/env python3
"""Check the three graph screens produced by host_ui ... graph."""
import glob

def fail(msg):
    print("FAIL:", msg)
    raise SystemExit(1)

def main():
    snaps = sorted(glob.glob("build/ui/*.txt"))
    if not snaps:
        fail("no graph UI snapshots")
    joined = "\n".join(open(p, encoding="utf-8").read() for p in snaps)
    for needle in ["GRAPH  LINE", "GRAPH  BAR", "GRAPH  MIXED", "GRAPH  PIE",
                   "Graph range A1:B3", "Press any key to return"]:
        if needle not in joined:
            fail("missing %r in graph snapshots" % needle)
    print("GRAPH UI OK:", len(snaps), "snapshots")

if __name__ == "__main__":
    main()
