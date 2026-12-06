#!/usr/bin/env python3
"""Create a LibreOffice-style ODS with a DEFLATE content.xml for reader tests."""
import sys
import zipfile

CONTENT = '''<?xml version="1.0" encoding="UTF-8"?>
<office:document-content
 xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0"
 xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0"
 xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0"
 xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0"
 xmlns:of="urn:oasis:names:tc:opendocument:xmlns:of:1.2"
 office:version="1.2">
 <office:automatic-styles>
  <style:style style:name="wide" style:family="table-column">
   <style:table-column-properties style:column-width="1.2in"/>
  </style:style>
 </office:automatic-styles>
 <office:body><office:spreadsheet><table:table table:name="External">
  <table:table-column table:style-name="wide" table:number-columns-repeated="4"/>
  <table:table-row>
   <table:table-cell office:value-type="string"><text:p>Name</text:p></table:table-cell>
   <table:table-cell office:value-type="string"><text:p>Value</text:p></table:table-cell>
   <table:table-cell table:number-columns-repeated="2"/>
  </table:table-row>
  <table:table-row>
   <table:table-cell office:value-type="string"><text:p>one</text:p></table:table-cell>
   <table:table-cell office:value-type="float" office:value="10"/>
  </table:table-row>
  <table:table-row>
   <table:table-cell office:value-type="string"><text:p>two</text:p></table:table-cell>
   <table:table-cell office:value-type="float" office:value="20"/>
  </table:table-row>
  <table:table-row>
   <table:table-cell office:value-type="string"><text:p>sum</text:p></table:table-cell>
   <table:table-cell office:value-type="float" office:value="30" table:formula="of:=SUM([.B2:.B3])"/>
  </table:table-row>
  <table:table-row table:number-rows-repeated="5"/>
 </table:table></office:spreadsheet></office:body>
</office:document-content>
'''

MANIFEST = '''<?xml version="1.0" encoding="UTF-8"?>
<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.2">
 <manifest:file-entry manifest:full-path="/" manifest:media-type="application/vnd.oasis.opendocument.spreadsheet"/>
 <manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/>
</manifest:manifest>
'''

def main(path):
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mimetype", "application/vnd.oasis.opendocument.spreadsheet", compress_type=zipfile.ZIP_STORED)
        z.writestr("META-INF/manifest.xml", MANIFEST, compress_type=zipfile.ZIP_DEFLATED)
        z.writestr("content.xml", CONTENT, compress_type=zipfile.ZIP_DEFLATED)
    print("wrote", path)

if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("usage: make_ext_ods.py FILE", file=sys.stderr)
        raise SystemExit(2)
    main(sys.argv[1])
