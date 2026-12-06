#!/usr/bin/env python3
"""Keep VERSION, src/version.h and CHANGELOG.md in sync."""
import re
import sys

def main():
    version = open("VERSION", encoding="utf-8").read().strip()
    header = open("src/version.h", encoding="utf-8").read()
    m = re.search(r'#define\s+SGCALC_VERSION\s+"([^"]+)"', header)
    if not m:
        print("FAIL: SGCALC_VERSION is not defined in src/version.h")
        return 1
    if m.group(1) != version:
        print("FAIL: VERSION=%s but src/version.h has %s" % (version, m.group(1)))
        return 1
    changelog = open("CHANGELOG.md", encoding="utf-8").read()
    if ("## " + version) not in changelog:
        print("FAIL: CHANGELOG.md has no '## %s' section" % version)
        return 1
    print("VERSION OK:", version)
    return 0

if __name__ == "__main__":
    sys.exit(main())
