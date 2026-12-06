#!/usr/bin/env python3
"""Check auto-fit, multi-row cell text and cell colour/border attributes."""
import glob

def fail(msg):
    print("FAIL:", msg)
    raise SystemExit(1)

def main():
    snaps = sorted(glob.glob("build/ui/*.txt"))
    attrs = sorted(glob.glob("build/ui/*.attr"))
    if not snaps or not attrs:
        fail("no format UI snapshots")
    joined = "\n".join(open(p, encoding="utf-8").read() for p in snaps)
    if "This is a long line" not in joined:
        fail("auto-fit long text not visible")
    blob = "\n".join(open(p, encoding="utf-8").read() for p in attrs)
    vals = [int(x, 16) for x in blob.split()]
    if not any((v & 0xFF) == 0x1A for v in vals):
        fail("text colour 10 / background 1 attribute not found")
    if not any(v & 0x00002000 for v in vals):
        fail("bottom border (underline) attribute not found")
    if not any(v & 0x00800000 for v in vals):
        fail("right border (left-line) attribute not found")
    # The row-number gutter (column 0, first data row) must have both the
    # right line and the bottom line, like the data cells.
    first = open(attrs[0], encoding="utf-8").read().splitlines()
    gutter = int(first[4].split()[0], 16)
    if not (gutter & 0x00002000):
        fail("row-number gutter bottom border missing")
    if not (gutter & 0x01000000):
        fail("row-number gutter right border missing")
    print("FORMAT UI OK:", len(snaps), "snapshots")

if __name__ == "__main__":
    main()
