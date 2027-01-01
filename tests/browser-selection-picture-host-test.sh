#!/bin/sh
# Checks that the selection's color is put over the pictures it holds (img,
# with its borders, a video and an input of type image), and not over those
# outside it, hidden ones or those of user-select none.
# Last line: browser-selection-picture-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-picture-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-picture}
name=browser-selection-picture-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$browser" "$work" "$name" <<'PY'
import base64, os, struct, subprocess, sys, zlib

browser, work, test_name = sys.argv[1:4]
W = 400
H = 640

def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

def png(color):
    rows = (b"\0" + bytes(color) * 8) * 8
    data = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 8, 8, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    return "data:image/png;base64," + base64.b64encode(data).decode()

BLACK = png((0, 0, 0, 255))
CLEAR = png((0, 0, 0, 0))
SIZE = "width:40px;height:40px;"
# The engine's selection color over white and over black.
ON_WHITE = (184, 216, 255)
ON_BLACK = (18, 50, 89)
NONE = (0, 0, 0)
WHITE = (255, 255, 255)

# Each row's label, its HTML (its first 40 pixels hold the picture) and the color at the picture's middle.
ROWS = [
    ("img", '<img src="%s" style="%s">a' % (BLACK, SIZE), ON_BLACK),
    ("clear-img", '<img src="%s" style="%s">a' % (CLEAR, SIZE), ON_WHITE),
    ("img-alone", '<img src="%s" style="%s">' % (BLACK, SIZE), ON_BLACK),
    ("img-border", '<img src="%s" style="width:20px;height:20px;border:10px solid #000">a' % CLEAR, ON_WHITE),
    ("video", '<video style="%sbackground:#000"></video>a' % SIZE, ON_BLACK),
    ("input-image", '<input type=image src="%s" style="%s">a' % (BLACK, SIZE), ON_BLACK),
    ("user-select-none", '<img src="%s" style="%suser-select:none">a' % (BLACK, SIZE), NONE),
    ("hidden", '<img src="%s" style="%svisibility:hidden">a' % (BLACK, SIZE), WHITE),
    ("no-picture", '<span style="display:inline-block;%sbackground:#000"></span>a' % SIZE, NONE),
    ("outside", '<img src="%s" style="%s">a' % (BLACK, SIZE), NONE),
]

page = ('<!doctype html><meta charset=utf-8><style>body{margin:0;font:16px/20px sans-serif}'
        'div.r{height:60px;overflow:hidden}</style><div id=s>')
for label, html, color in ROWS[:-1]:
    page += '<div class=r>%s</div>' % html
page += '</div><div class=r>%s</div><script>getSelection().selectAllChildren(s)</script>' % ROWS[-1][1]
path = os.path.join(work, "test.html")
with open(path, "w") as f:
    f.write(page)
ppm = os.path.join(work, "test.ppm")
subprocess.run([browser, "--run", "--settle-ms=400", "--output=" + ppm, "--width=%d" % W, "--height=%d" % H, path],
               cwd=work, capture_output=True, timeout=120)
with open(ppm, "rb") as f:
    data = f.read().split(b"\n", 3)[3]

failed = 0
def check(label, x, y, want):
    global failed
    at = (y * W + x) * 3
    got = tuple(data[at:at + 3])
    if all(abs(a - b) <= 6 for a, b in zip(got, want)):
        print("PASS %s" % label)
    else:
        print("FAIL %s: got %r, want %r" % (label, got, want))
        failed = 1

for index, (label, html, color) in enumerate(ROWS):
    check(label, 20, 60 * index + 20, color)
# A picture's border is covered too.
check("img-border-edge", 3, 60 * 3 + 20, ON_BLACK)

print("%s: %s" % (test_name, "FAIL" if failed else "PASS"))
sys.exit(1 if failed else 0)
PY
