#!/bin/sh
# VERSION の program= / dictionary= を +1 する。
# 使い方: scripts/bump_version.sh program|dict|both
set -e
cd "$(dirname "$0")/.."
kind=${1:-program}
python3 - "$kind" <<'PY'
import re, sys
from pathlib import Path

kind = sys.argv[1]
ver = Path("VERSION").read_text(encoding="utf-8")
vals = {}
for line in ver.splitlines():
    if "=" in line:
        k, v = line.split("=", 1)
        vals[k.strip()] = v.strip()

def bump(s):
    m = re.fullmatch(r"R(\d{2})\.(\d{3})", s)
    if not m:
        raise SystemExit(f"bad version: {s}")
    major, minor = int(m.group(1)), int(m.group(2)) + 1
    if minor > 999:
        major += 1
        minor = 1
    return f"R{major:02d}.{minor:03d}"

if kind in ("program", "both"):
    vals["program"] = bump(vals["program"])
if kind in ("dict", "dictionary", "both"):
    vals["dictionary"] = bump(vals["dictionary"])

Path("VERSION").write_text(
    f"program={vals['program']}\ndictionary={vals['dictionary']}\n",
    encoding="utf-8")

h = Path("include/sgnanoime.h")
s = h.read_text(encoding="utf-8")
s = re.sub(r'#define SGIME_VERSION "[^"]*"',
           f'#define SGIME_VERSION "{vals["program"]}"', s)
h.write_text(s, encoding="utf-8")
print(f"program={vals['program']} dictionary={vals['dictionary']}")
PY
