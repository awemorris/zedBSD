#!/bin/sh
# Checks on the Linux host that the browser draws characters of less used scripts, which pages also take as ornaments,
# and of the scripts of India and Sri Lanka from the desktop's fonts: each is drawn on a line of its own and compared
# with the line of a character Unicode has not assigned, which shows the box of a character no font has.
# Last line: browser-script-fonts-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-script-fonts-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-script-fonts}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-script-fonts-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
WIDTH, LINE = 160, 80
failures = 0

# The scripts and the characters looked at of each.
SCRIPTS = [
    ("Cham", (0xAA5C, 0xAA04)),
    ("Batak", (0x1BD3, 0x1BE4)),
    ("Tai Viet", (0xAA94, 0xAA86)),
    ("Tai Le", (0x196B,)),
    ("Vai", (0xA564, 0xA5C3, 0xA51B)),
    ("Linear A", (0x1065A,)),
    ("Tagbanwa", (0x1770,)),
    ("Lepcha", (0x1C3B,)),
    ("Inscriptional Pahlavi", (0x10B69,)),
    ("Balinese", (0x1B61,)),
    ("Egyptian Hieroglyphs", (0x1318F, 0x13083, 0x13362, 0x131FC, 0x1319D, 0x13286)),
    ("Tamil", (0x0B95, 0x0BBF, 0x0BE6)),
    ("Telugu", (0x0C15, 0x0C60)),
    ("Gujarati", (0x0A95, 0x0ABF)),
    ("Gurmukhi", (0x0A15, 0x0A3F)),
    ("Malayalam", (0x0D15, 0x0D46)),
    ("Sinhala", (0x0D9A, 0x0DD9)),
    ("Oriya", (0x0B15, 0x0B47)),
]
# Two characters Unicode has not assigned: the box, and a proof that the box is one picture.
MISSING = (0x0378, 0x0379)

characters = list(MISSING)
for _, members in SCRIPTS:
    characters.extend(members)
with open(os.path.join(work, "page.html"), "w") as page:
    page.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body{margin:0;background:#fff;color:#000}'
               'div{height:%dpx;line-height:%dpx;font-size:36px;overflow:hidden}</style></head><body>%s</body></html>'
               % (LINE, LINE, "".join("<div>&#x%X;</div>" % c for c in characters)))
picture = os.path.join(work, "page.ppm")
result = subprocess.run([browser, "--render", "--output=" + picture, "--width=%d" % WIDTH,
                         "--height=%d" % (LINE * len(characters)), "page.html"],
                        cwd=work, capture_output=True, text=True, errors="replace", timeout=120)
if result.returncode != 0:
    print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    print("browser-script-fonts-host-test: FAIL")
    sys.exit(1)
with open(picture, "rb") as data:
    pixels = data.read().split(b"\n", 3)[3]
row = WIDTH * 3 * LINE
lines = [pixels[at * row:(at + 1) * row] for at in range(len(characters))]
white = b"\xff" * row
box = lines[0]
if box == white or lines[1] != box:
    print("FAIL: a character no font has is not drawn as one box")
    failures += 1

# Each character is drawn, and not as the box.
at = len(MISSING)
for name, members in SCRIPTS:
    for c in members:
        ok = lines[at] != white and lines[at] != box
        print("%s: %s U+%04X" % ("ok" if ok else "FAIL", name, c))
        if not ok:
            failures += 1
        at += 1
print("browser-script-fonts-host-test: %s" % ("FAIL (%d)" % failures if failures else "PASS"))
sys.exit(1 if failures else 0)
PY
