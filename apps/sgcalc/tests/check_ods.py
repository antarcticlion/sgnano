#!/usr/bin/env python3
"""Structural checks for an ODS written by SGCALC."""
import sys
import zipfile
import xml.etree.ElementTree as ET

NS = {
    "office": "urn:oasis:names:tc:opendocument:xmlns:office:1.0",
    "table": "urn:oasis:names:tc:opendocument:xmlns:table:1.0",
    "text": "urn:oasis:names:tc:opendocument:xmlns:text:1.0",
    "style": "urn:oasis:names:tc:opendocument:xmlns:style:1.0",
    "fo": "urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0",
}

def fail(msg):
    print("FAIL:", msg)
    raise SystemExit(1)

def main(path):
    with zipfile.ZipFile(path) as z:
        infos = z.infolist()
        if infos[0].filename != "mimetype":
            fail("mimetype is not the first ZIP entry")
        if infos[0].compress_type != zipfile.ZIP_STORED:
            fail("mimetype is compressed")
        if z.read("mimetype") != b"application/vnd.oasis.opendocument.spreadsheet":
            fail("bad mimetype")
        if "META-INF/manifest.xml" not in z.namelist():
            fail("manifest.xml missing")
        content = z.read("content.xml")
    root = ET.fromstring(content)
    tables = root.findall(".//table:table", NS)
    if len(tables) != 1:
        fail("expected one table")
    if tables[0].get("{%s}name" % NS["table"]) != "SGCALC Test":
        fail("sheet name not preserved")

    # Collect cells with formulas and text.
    formulas = []
    texts = []
    for cell in tables[0].iter("{%s}table-cell" % NS["table"]):
        f = cell.get("{%s}formula" % NS["table"])
        if f:
            formulas.append(f)
        texts.append("".join(cell.itertext()))

    expected = [
        "of:=[.B2]*[.C2]",
        "of:=[.B3]*[.C3]",
        "of:=SUM([.D2:.D3])",
        "of:=IF([.D4]>5;\"OK\";\"NG\")",
    ]
    for f in expected:
        if f not in formulas:
            fail("formula %r not found (got %r)" % (f, formulas))
    alltext = "\n".join(texts)
    for needle in ["Item", "Apple", "Text with <&> \"quotes\"", "multi", "line"]:
        if needle not in alltext:
            fail("text %r not found" % needle)

    # Column width styles are present and used.
    styles = {}
    colour_styles = {}
    row_styles = {}
    for st in root.findall(".//style:style", NS):
        name = st.get("{%s}name" % NS["style"])
        prop = st.find("style:table-column-properties", NS)
        if name and prop is not None:
            styles[name] = prop.get("{%s}column-width" % NS["style"])
        if name and st.get("{%s}family" % NS["style"]) == "table-cell":
            tp = st.find("style:text-properties", NS)
            cp = st.find("style:table-cell-properties", NS)
            colour_styles[name] = (
                tp.get("{%s}color" % NS["fo"]) if tp is not None else None,
                cp.get("{%s}background-color" % NS["fo"]) if cp is not None else None,
            )
        if name and st.get("{%s}family" % NS["style"]) == "table-row":
            rp = st.find("style:table-row-properties", NS)
            if rp is not None:
                row_styles[name] = rp.get("{%s}row-height" % NS["style"])
    cols = tables[0].findall("table:table-column", NS)
    if not cols:
        fail("no table columns")
    widths = []
    for c in cols:
        w = styles.get(c.get("{%s}style-name" % NS["table"]))
        if w:
            widths.append(w)
    if "1.280in" not in widths:
        fail("column width 1.280in not found (got %r)" % widths)
    if colour_styles.get("ce10_4") != ("#ff0000", "#007700"):
        fail("cell colour style ce10_4 is missing or wrong: %r" % (colour_styles.get("ce10_4"),))
    if not row_styles.get("ro3"):
        fail("row-height style ro3 is missing")
    if 'table:style-name="ro3"' not in content.decode("utf-8"):
        fail("row-height style ro3 is not used")

    print("ODS OK:", path)

if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("usage: check_ods.py FILE", file=sys.stderr)
        raise SystemExit(2)
    main(sys.argv[1])
