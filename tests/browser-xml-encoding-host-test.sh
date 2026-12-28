#!/bin/sh
# Checks on the Linux host which encoding an XML document opened by itself (an SVG, an XHTML and a plain XML one) is
# read in, as document.characterSet says and its text shows: the byte order mark's, else the XML declaration's, else
# UTF-8, whatever its bytes look like and whatever a meta element of it says.
# Last line: browser-xml-encoding-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-xml-encoding-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-xml-encoding}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-xml-encoding-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0
JAPANESE = "\u65e5\u672c\u8a9e"
SAY = '<script%s>console.log(document.characterSet + " " + escape(document.getElementById("t").textContent))</script>'
SVG = '<svg xmlns="http://www.w3.org/2000/svg" width="300" height="60"><text id="t" y="30">%s</text>' + SAY % "" + "</svg>"
XHTML = ('<html xmlns="http://www.w3.org/1999/xhtml"><head><meta charset="Shift_JIS"/></head><body><p id="t">%s</p>' +
         SAY % "" + "</body></html>")
XML = '<r><t id="t">%s</t>' + SAY % ' xmlns="http://www.w3.org/1999/xhtml"' + "</r>"
DECLARED = '<?xml version="1.0" encoding="Shift_JIS"?>'

def check(name, data, want):
    global failures
    with open(os.path.join(work, name), "wb") as out:
        out.write(data)
    result = subprocess.run([browser, "--run", "--width=400", "--height=200", os.path.join(work, name)],
                            capture_output=True, text=True, errors="replace", timeout=60)
    got = result.stdout.strip()
    print("%s: %s%s" % ("ok" if got == want else "FAIL", name, "" if got == want else " (%r, not %r)" % (got, want)))
    if got != want:
        failures += 1

ESCAPED = "%u65E5%u672C%u8A9E"
check("ascii.svg", (SVG % "abc").encode(), "UTF-8 abc")
check("utf8.svg", (SVG % JAPANESE).encode(), "UTF-8 " + ESCAPED)
check("declared.svg", (DECLARED + SVG % JAPANESE).encode("cp932"), "Shift_JIS " + ESCAPED)
check("utf16.svg", b"\xff\xfe" + (SVG % JAPANESE).encode("utf-16-le"), "UTF-16LE " + ESCAPED)
check("mark.svg", b"\xef\xbb\xbf" + (DECLARED + SVG % JAPANESE).encode(), "UTF-8 " + ESCAPED)
check("ascii.xhtml", (XHTML % "abc").encode(), "UTF-8 abc")
check("ascii.xml", (XML % "abc").encode(), "UTF-8 abc")

if failures == 0:
    print("browser-xml-encoding-host-test: PASS")
else:
    print("browser-xml-encoding-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
