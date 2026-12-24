#!/bin/sh
# Checks the <image> of an inline svg on the Linux host, its pictures served
# late by a web server of its own: the place and size (attributes, percentages,
# auto, a style rule), preserveAspectRatio, clip paths, masks, a use, opacity,
# a picture shown much smaller, a script's change of href, a picture also used
# far below the viewport, a click, and that an svg in an <img> fetches nothing.
# Last line: browser-svg-image-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-image-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-image}
name=browser-svg-image-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/pages" || exit 1
status=0
server=

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The pictures (and data: URLs of one), and the page's cells: each 40 pixels
# square in a row of 8, 50 pixels apart.
cat > "$work/make.py" <<'PY'
import base64, struct, sys, zlib

def png(path, width, height, colour):
    rows = b''.join(b'\0' + b''.join(bytes(colour(x, y)) for x in range(width)) for y in range(height))
    chunks = [(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)), (b'IDAT', zlib.compress(rows)), (b'IEND', b'')]
    data = b'\x89PNG\r\n\x1a\n' + b''.join(struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body)) for kind, body in chunks)
    open(path, 'wb').write(data)
    return data

pages = sys.argv[1]
# Left half red, right half blue, 20 by 10.
halves = png(pages + '/lr.png', 20, 10, lambda x, y: (255, 0, 0) if x < 10 else (0, 0, 255))
png(pages + '/green.png', 4, 4, lambda x, y: (0, 160, 0))
png(pages + '/far.png', 4, 4, lambda x, y: (0, 160, 0))
png(pages + '/never.png', 4, 4, lambda x, y: (0, 160, 0))
# A checkerboard of single pixels, which averages to grey.
png(pages + '/check.png', 400, 400, lambda x, y: (255, 255, 255) if (x + y) % 2 else (0, 0, 0))
url = 'data:image/png;base64,' + base64.b64encode(halves).decode()

open(pages + '/inner.svg', 'w').write('<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40">'
    '<image href="never.png" width="40" height="40"/><rect x="20" width="20" height="40" fill="#f00"/></svg>')

whole = 'width="40" height="40" preserveAspectRatio="none"'
cells = [
    '<image href="lr.png" width="40" height="40"/>',
    '<image xlink:href="%s" %s/>' % (url, whole),
    '<image href="lr.png" width="100%" height="50%" preserveAspectRatio="none"/>',
    '<image href="lr.png"/>',
    '<image href="lr.png" width="40"/>',
    '<image href="lr.png" x="10" y="10" width="20" height="20" preserveAspectRatio="xMidYMid slice"/>',
    '<clipPath id="c6"><circle cx="20" cy="20" r="20"/></clipPath><g clip-path="url(#c6)"><image href="lr.png" %s/></g>' % whole,
    '<defs><image id="u7" href="lr.png" width="20" height="40" preserveAspectRatio="none"/></defs><use href="#u7" x="10"/>',
    '<image class="s" href="lr.png" preserveAspectRatio="none"/>',
    '<image href="lr.png" opacity=".5" %s/>' % whole,
    '<image href="data:image/png;base64,AAAA" %s/>' % whole,
    '<image href="lr.png" visibility="hidden" %s/>' % whole,
    '<image id="s12" href="lr.png" %s/>' % whole,
    '<mask id="m13"><rect width="20" height="40" fill="#fff"/></mask><g mask="url(#m13)"><image href="lr.png" %s/></g>' % whole,
    '<image href="check.png" %s/>' % whole,
    None,
    '<image href="far.png" %s/>' % whole,
]
html = ['<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff;height:6000px}'
    'svg,img{position:absolute;width:40px;height:40px}.s{x:10px;y:10px;width:20px;height:20px}</style><body>']
for index, inner in enumerate(cells):
    place = 'left:%dpx;top:%dpx' % (index % 8 * 50, index // 8 * 50)
    if inner is None:
        html.append('<img src="inner.svg" style="%s">' % place)
    else:
        html.append('<svg style="%s">%s</svg>' % (place, inner))
# The picture of cell 16 is also an <img> far below the viewport.
html.append('<img src="far.png" style="left:0;top:5000px">')
html.append('<script>setTimeout(function () { document.getElementById("s12").setAttribute("href", "green.png"); }, 100);</script>')
open(pages + '/image.html', 'w').write('\n'.join(html))

# A click on the picture finds the <image>, one beside its rectangle the svg.
open(pages + '/click.html', 'w').write('<!DOCTYPE html><style>body{margin:0}svg{width:100px;height:100px}</style><body>'
    '<svg id="o"><image id="i" href="lr.png" width="40" height="40"/></svg>'
    '<script>document.addEventListener("click", function (e) { console.log("CLICK " + e.target.id); });</script>')
PY
/usr/bin/python3 -I "$work/make.py" "$work/pages" || { echo "$name: FAIL (pages)"; exit 1; }

cat > "$work/check.py" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
scale = int(sys.argv[2])
width, height = 400 * scale, 150 * scale
pixels = data[len(data) - width * height * 3:]
def at(x, y):
    return tuple(pixels[(y * width + x) * 3:(y * width + x) * 3 + 3])
red, blue, white, green, grey = (255, 0, 0), (0, 0, 255), (255, 255, 255), (0, 160, 0), (128, 128, 128)
pale = (255, 128, 128)
# By the cell's number: points in it and their colours.
cells = {
    'meet': (0, [(10, 20, red), (30, 20, blue), (20, 5, white), (20, 35, white)]),
    'data-xlink': (1, [(10, 5, red), (30, 35, blue)]),
    'percent': (2, [(10, 10, red), (30, 10, blue), (10, 30, white)]),
    'auto': (3, [(5, 5, red), (15, 5, blue), (25, 5, white), (5, 15, white)]),
    'auto-height': (4, [(5, 5, red), (35, 15, blue), (20, 25, white)]),
    'slice': (5, [(15, 20, red), (25, 20, blue), (5, 20, white), (35, 20, white)]),
    'clip': (6, [(10, 20, red), (30, 20, blue), (2, 2, white)]),
    'use': (7, [(15, 20, red), (25, 20, blue), (5, 20, white)]),
    'style': (8, [(15, 20, red), (25, 20, blue), (5, 5, white), (35, 35, white)]),
    'opacity': (9, [(10, 20, pale)]),
    'broken': (10, [(10, 20, white)]),
    'hidden': (11, [(10, 20, white)]),
    'script-href': (12, [(10, 20, green), (30, 20, green)]),
    'mask': (13, [(10, 20, red), (30, 20, white)]),
    'reduced': (14, [(20, 20, grey), (21, 21, grey), (7, 33, grey)]),
    'in-img': (15, [(10, 20, white), (30, 20, red)]),
    'far-shared': (16, [(10, 20, green), (30, 20, green)]),
}
bad = []
# At twice the scale the checkerboard's blocks are 5 pixels square, 12 or 13
# of the 25 white: 122 or 133 rather than 128.
for label, (index, points) in cells.items():
    allowed = 6 if label == 'reduced' else 3
    for x, y, colour in points:
        got = at((index % 8 * 50 + x) * scale, (index // 8 * 50 + y) * scale)
        if max(abs(a - b) for a, b in zip(got, colour)) > allowed:
            bad.append((label, x, y, got, colour))
for entry in bad:
    print(entry)
sys.exit(1 if bad else 0)
PY

# The server, on a port of the system's choice, which answers a picture half a
# second late (a port a run before left is taken away first).
: > "$work/port"
: > "$work/server.log"
/usr/bin/python3 -I - "$work/pages" > "$work/port" 2> "$work/server.log" <<'PY' &
import functools, http.server, sys, time

class Handler(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path.endswith('.png'):
            time.sleep(0.5)
        super().do_GET()

server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Handler, directory=sys.argv[1]))
print(server.server_address[1], flush=True)
server.serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }
base="http://127.0.0.1:$port"

# Renders the page one way and checks the picture: a label, the scale and the options.
check() {
	label=$1
	scale=$2
	shift 2
	timeout 60 "$browser" "$@" --output="$work/$label.ppm" --width=$((400 * scale)) --height=$((150 * scale)) "$base/image.html" > "$work/$label.log" 2>&1
	if [ $? -ne 0 ]; then
		case $label in
		render-gpu) echo "SKIP $label" ;;
		*) echo "FAIL $label"; status=1 ;;
		esac
		return
	fi
	if /usr/bin/python3 -I "$work/check.py" "$work/$label.ppm" "$scale"; then echo "PASS $label"; else echo "FAIL $label"; status=1; fi
}
check render 1 --render --async
check render-gpu 1 --render-gpu --async
check render-threads 1 --render --threads
check render-scale 2 --render --async --device-scale=2

# The click.
timeout 60 "$browser" --run --async --width=200 --height=150 --click=10,20 "$base/click.html" > "$work/click.log" 2>&1
timeout 60 "$browser" --run --async --width=200 --height=150 --click=70,70 "$base/click.html" > "$work/beside.log" 2>&1
if grep -q '^CLICK i$' "$work/click.log" && grep -q '^CLICK o$' "$work/beside.log"; then
	echo "PASS click"
else
	echo "FAIL click"
	status=1
fi

# The picture an svg of an <img> names was not asked for.
if grep -q 'GET /inner.svg' "$work/server.log" && ! grep -q 'GET /never.png' "$work/server.log"; then
	echo "PASS img-fetches-nothing"
else
	echo "FAIL img-fetches-nothing"
	status=1
fi

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
