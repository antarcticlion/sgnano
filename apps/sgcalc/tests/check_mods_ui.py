#!/usr/bin/env python3
"""Check the filer-style function-key bar and modifier display."""
import glob

def fail(msg):
    print("FAIL:", msg)
    raise SystemExit(1)

def main():
    snaps = sorted(glob.glob("build/ui/*.txt"))
    if not snaps:
        fail("no modifier UI snapshots")
    joined = "\n".join(open(p, encoding="utf-8").read() for p in snaps)
    for needle in ["[SHIFT]", "[CTRL]", "[ALT]"]:
        if needle not in joined:
            fail("missing %s in snapshots" % needle)
    for needle in ["1 情 報", "1 新 規", "12 終 了"]:
        if needle not in joined:
            fail("missing modifier label %r" % needle)
    print("MODS UI OK:", len(snaps), "snapshots")

if __name__ == "__main__":
    main()
