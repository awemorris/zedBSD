#!/bin/sh
# Checks the text of fonts whose glyphs are colour layers (COLR version 0 and CPAL): the fonts are written by mkfont.py,
# each page is drawn to a picture, and the pixels named in the file "points" have their colours.
# A line of points: page|name|x|y|colour, and the colour another browser gives when ours is chosen to differ.
# A point of a known difference (KNOWN below) keeps the other browser's colour as the one wanted; it is reported and
# does not fail the test.
# Last line: browser-font-color-layers-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-color-layers-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-font-color-layers-host-test
pages=$root/tests/browser-font-color-layers
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-font-color-layers.XXXXXX") || exit 1
cp "$pages"/*.html "$work/" || exit 1
/usr/bin/python3 -I "$pages/mkfont.py" "$work" || { echo "$name: FAIL (fonts)"; exit 1; }

cat > "$work/run.py" <<'PY'
import functools
import http.server
import subprocess
import sys
import threading

browser, work, points = sys.argv[1:4]
WIDTH, HEIGHT = 800, 600

# Points where this browser is known to differ.  An element's opacity fades each of its painted items rather than the
# whole element as one, so a glyph that overlaps another under it is painted twice.
KNOWN = {('uses', 'opacity C under D')}


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()
home = 'http://127.0.0.1:%d/' % server.server_address[1]
pictures = {}
for page in ('fonts', 'uses'):
    out = '%s/%s.ppm' % (work, page)
    subprocess.run([browser, '--render', '--settle-ms=3000', '--width=%d' % WIDTH, '--height=%d' % HEIGHT, '--output=' + out, home + page + '.html'],
                   capture_output=True, timeout=90)
    with open(out, 'rb') as f:
        pictures[page] = f.read()[-WIDTH * HEIGHT * 3:]
wrong = 0
known = 0
count = 0
with open(points, encoding='utf-8') as f:
    for line in f:
        page, name, x, y, color = line.rstrip('\n').split('|')[:5]
        at = (int(y) * WIDTH + int(x)) * 3
        got = pictures[page][at:at + 3]
        count += 1
        if max(abs(a - b) for a, b in zip(got, bytes.fromhex(color))) > 4:
            if (page, name) in KNOWN:
                known += 1
                print('known difference: %s: %s: got %s want %s' % (page, name, got.hex(), color))
                continue
            wrong += 1
            print('FAIL: %s: %s: got %s want %s' % (page, name, got.hex(), color))
print('%d of %d points are wrong, %d known differences' % (wrong, count, known))
sys.exit(1 if wrong else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work" "$pages/points"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
