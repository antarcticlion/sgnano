#!/usr/bin/env python3
"""Structural checks for the committed demo files."""
import csv
import glob
import os
import sys
import zipfile
import xml.etree.ElementTree as ET

EXPECTED = [
    "demo/01_basic/grid_basics.ods",
    "demo/01_basic/edit_and_delete.ods",
    "demo/01_basic/copy_paste.csv",
    "demo/02_formulas/arithmetic.ods",
    "demo/02_formulas/aggregate.ods",
    "demo/02_formulas/logic_text.ods",
    "demo/02_formulas/math_functions.ods",
    "demo/02_formulas/errors.ods",
    "demo/03_formatting/palette.ods",
    "demo/03_formatting/borders_and_heights.ods",
    "demo/03_formatting/row_heights.ods",
    "demo/03_formatting/column_widths.ods",
    "demo/03_formatting/auto_fit.ods",
    "demo/03_formatting/formatting.fods",
    "demo/04_graphs/graph_line.ods",
    "demo/04_graphs/graph_bar.ods",
    "demo/04_graphs/graph_pie.ods",
    "demo/04_graphs/graph_mixed.ods",
    "demo/05_files/csv_import.csv",
    "demo/05_files/formulas_export.csv",
    "demo/05_files/libreoffice_format.ods",
    "demo/05_files/flat_format.fods",
]


def fail(msg):
    print("FAIL:", msg)
    raise SystemExit(1)


def check_ods(path):
    with zipfile.ZipFile(path) as z:
        names = set(z.namelist())
        if "mimetype" not in names or "content.xml" not in names:
            fail("%s: missing ODS entries" % path)
        if z.read("mimetype") != b"application/vnd.oasis.opendocument.spreadsheet":
            fail("%s: wrong mimetype" % path)
        ET.fromstring(z.read("content.xml"))


def check_fods(path):
    ET.parse(path)


def check_csv(path):
    with open(path, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.reader(f))
    if not rows:
        fail("%s: empty CSV" % path)


def main():
    missing = [p for p in EXPECTED if not os.path.exists(p)]
    if missing:
        fail("missing demo files: %s" % ", ".join(missing))
    for path in EXPECTED:
        if path.endswith(".ods"):
            check_ods(path)
        elif path.endswith(".fods"):
            check_fods(path)
        elif path.endswith(".csv"):
            check_csv(path)
        else:
            fail("%s: unknown demo extension" % path)
    extra = sorted(set(glob.glob("demo/*/*")) - set(EXPECTED))
    if extra:
        fail("unexpected demo files: %s" % ", ".join(extra))
    print("DEMO OK:", len(EXPECTED), "files")


if __name__ == "__main__":
    main()
