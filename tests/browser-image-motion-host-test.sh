#!/bin/sh
# Checks how a page shows a moving picture: a GIF of two frames shows its
# first one, read at once (a file, a data: URL) and fetched and decoded by the
# decode threads (http), with its size and its load event as a still picture's.
# An animated PNG whose default picture is not among its frames shows the
# first frame, when the browser reads animated PNG files (image/anim-png.c).
# On a page whose frames a drawing thread presents the pictures move: they are
# played as often as their file says, with no layout of the page, only while
# they are on the viewport (a frame's too, and one a style names) and the
# page is seen, and they leave the decoding of other pictures its turn; a page
# drawn with no drawing thread shows the first frame.  With a GPU, a small
# picture that moves does not fill the atlas of the GPU.
# Last line: browser-image-motion-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-motion-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-motion}
name=browser-image-motion-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

/usr/bin/python3 tests/browser-image-anim-frames.py "$work" || { echo "$name: FAIL (pictures)"; exit 1; }
png=0
[ -f userland/desktop/libbrowser/image/anim-png.c ] && png=1

# The page: each picture as an <img> of its file and as one of a data: URL, 100 pixels apart, a row for each file.
/usr/bin/python3 -I - "$work" "$png" <<'GEN' || exit 1
import base64
import sys

work = sys.argv[1]
names = ["first-previous.gif"]
if sys.argv[2] == "1":
    names.append("default.png")

images = ""
for row, name in enumerate(names):
    kind = "image/gif" if name.endswith(".gif") else "image/png"
    with open(work + "/" + name, "rb") as picture:
        data = base64.b64encode(picture.read()).decode()
    place = "position:absolute;top:%dpx;left:" % (row * 100)
    images += '<img style="%s0" src="%s">' % (place, name)
    images += '<img style="%s100px" src="data:%s;base64,%s">' % (place, kind, data)

with open(work + "/page.html", "w") as out:
    out.write("""<!DOCTYPE html><style>body{margin:0;background:#fff}</style>%s<script>
onload = function () {
	console.log('RES ' + Array.from(document.images).map(function (m) {
		return (m.complete ? '' : '?') + m.naturalWidth + 'x' + m.naturalHeight + '/' + m.width + 'x' + m.height;
	}).join(' '));
};
</script>""" % images)
GEN

# The colour at four points of each picture, worked out from the frames the pictures are made of (the first frame of the
# GIF is a green square in the top left quarter of an otherwise clear canvas; that of the PNG is green all over).
size=64x64/64x64
echo "RES $size $size" > "$work/expected.load"
cat > "$work/expected.pixels" <<'WANT'
first-previous.gif file green white white white
first-previous.gif data green white white white
WANT
if [ "$png" -eq 1 ]; then
	echo "RES $size $size $size $size" > "$work/expected.load"
	cat >> "$work/expected.pixels" <<'WANT'
default.png file green green green green
default.png data green green green green
WANT
fi

# A server of the test's own, on a port the system picks.
: > "$work/port"
/usr/bin/python3 -I - "$work" "$work/port" <<'SERVE' 2> /dev/null &
import functools
import http.server
import sys

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
with open(sys.argv[2], "w") as out:
    out.write("%d\n" % server.server_address[1])
server.serve_forever()
SERVE
server=$!
trap 'kill $server' EXIT
tries=0
while [ ! -s "$work/port" ] && [ $tries -lt 100 ]; do sleep 0.1; tries=$((tries + 1)); done
port=$(cat "$work/port")

# look OUT.ppm: a line for each picture of the page, the colours at its four points.
look() {
	/usr/bin/python3 -I - "$1" "$png" <<'PY'
import sys

data = open(sys.argv[1], "rb").read()
fields = data.split(b"\n", 3)
width = int(fields[1].split()[0])
pixels = fields[3]

def colour(x, y):
    at = (y * width + x) * 3
    found = tuple(pixels[at:at + 3])
    if found == (0, 255, 0):
        return "green"
    if found == (255, 255, 255):
        return "white"
    return "other%s" % (found,)

names = ["first-previous.gif"]
if sys.argv[2] == "1":
    names.append("default.png")
for row, name in enumerate(names):
    for left, source in ((0, "file"), (100, "data")):
        top = row * 100
        points = [(16, 16), (48, 16), (16, 48), (48, 48)]
        print(name, source, " ".join(colour(left + x, top + y) for x, y in points))
PY
}

result=PASS

# check NAME: the load event's report (with --render a console line has a prefix) and the pictures of a run.
check() {
	sed -n 's/^console: //;/^RES /p' "$work/$1.out" > "$work/$1.load"
	look "$work/$1.ppm" > "$work/$1.pixels"
	if diff -u "$work/expected.load" "$work/$1.load" && diff -u "$work/expected.pixels" "$work/$1.pixels"; then
		echo "PASS $1"
	else
		echo "FAIL $1"
		result=FAIL
	fi
}

empty() {
	: > "$work/$1.out"
	: > "$work/$1.ppm"
}

# Read at once, on the page's thread.
empty once
timeout 60 "$browser" --render --width=320 --height=200 --output="$work/once.ppm" "file://$work/page.html" > "$work/once.out" 2>&1 ||
	{ echo "once: the program failed"; result=FAIL; }
check once

# Fetched, and decoded by the decode threads (looked at before the first frame's time is over, so that the picture has
# not moved yet).
empty threads
timeout 60 "$browser" --run --threads --settle-ms=100 --width=320 --height=200 --output="$work/threads.ppm" "http://127.0.0.1:$port/page.html" > "$work/threads.out" 2>&1 ||
	{ echo "threads: the program failed"; result=FAIL; }
check threads

# The pages of the moving pictures: one picture each unless said otherwise; a timer keeps each one running.
/usr/bin/python3 -I - "$work" <<'MOVING' || exit 1
import random
import sys

from PIL import Image

work = sys.argv[1]
TIMER = "<script>setInterval(function () {}, 100);</script>"


def page(name, body):
    with open(work + "/" + name + ".html", "w") as out:
        out.write("<!DOCTYPE html><style>body{margin:0;background:#fff}</style>" + body + TIMER)


# Noise of 400 by 400, whose decoding takes a while.
random.seed(1)
noise = Image.new("RGB", (400, 400))
noise.putdata([tuple(random.randrange(256) for _ in range(3)) for _ in range(400 * 400)])
noise.save(work + "/noise-large.png")

for name in ("loop-none", "loop-2", "red-green", "one", "tiny-fast"):
    page(name, "<img src=%s.gif>" % name)
page("default", "<img src=default.png>")
page("webp", "<img src=move.webp>")
below = '<div style="height:3000px"></div><img src=red-green.gif>'
page("below", below)
page("none", '<img style="display:none" src=red-green.gif>')
page("scrolled", below + "<script>setTimeout(function () { scrollTo(0, 3000); }, 1000);</script>")
page("frame", '<iframe srcdoc="<img src=red-green.gif>" width=200 height=150></iframe>')
page("background", '<div style="width:64px;height:64px;background:url(red-green.gif)"></div>')
large = "".join('<img width=40 height=40 src="large.gif?%d">' % n for n in range(12))
page("later", large + """<script>setTimeout(function () {
	var began = performance.now();
	var picture = new Image();
	picture.onload = function () {
		var took = performance.now() - began;
		console.log('RES ' + (took < 1000 ? 'fast' : 'slow ' + took));
	};
	picture.src = 'noise-large.png';
	document.body.appendChild(picture);
}, 500);</script>""")
page("canvas", "<img src=red-green.gif><img src=default.png><img src=move.webp>" + """<script>
var seen = {}, looks = 0;
function at(source) {
	var x = document.createElement('canvas').getContext('2d');
	x.fillStyle = source instanceof CanvasPattern ? source : '#000';
	if (source instanceof CanvasPattern)
		x.fillRect(0, 0, 64, 64);
	else
		x.drawImage(source, 0, 0);
	return x.getImageData(40, 40, 1, 1).data.join();
}
async function look() {
	var pictures = Array.from(document.images), index, one, x = document.createElement('canvas').getContext('2d');
	for (index = 0; index < pictures.length; index++) {
		one = at(pictures[index]) + ' ' + at(await createImageBitmap(pictures[index])) + ' ' + at(x.createPattern(pictures[index], 'repeat'));
		seen[index + ':' + one] = 1;
	}
	looks++;
	if (looks < 12)
		setTimeout(look, 170);
	else
		console.log('RES ' + Object.keys(seen).sort().join('|'));
}
onload = look;
</script>""")
MOVING

# move NAME PAGE MILLISECONDS [OPTION...]: runs a page with a drawing thread for a while; NAME.ppm is its picture at the end.
move() {
	run=$1
	shown=$2
	settle=$3
	shift 3
	empty "$run"
	timeout 60 "$browser" --run --threads --stats --settle-ms="$settle" --width=320 --height=200 "$@" --output="$work/$run.ppm" \
		"http://127.0.0.1:$port/$shown.html" > "$work/$run.out" 2>&1 || { echo "$run: the program failed"; result=FAIL; }
}

# counter RUN NAME: the counter of the last counters a run wrote (0 when it wrote none).
counter() {
	found=$(grep '^ZBROWSER STATS final' "$work/$1.out" | tail -n 1 | tr ' ' '\n' | sed -n "s/^$2=//p")
	echo "${found:-0}"
}

# pixel RUN: the colour of the picture at (16, 16), as "red green blue".
pixel() {
	/usr/bin/python3 -I -c 'import sys
data = open(sys.argv[1], "rb").read().split(b"\n", 3)
at = (16 * int(data[1].split()[0]) + 16) * 3
print(*data[3][at:at + 3])' "$work/$1.ppm"
}

# verdict NAME CONDITION... (a test(1) expression): says whether the check holds.
verdict() {
	check_name=$1
	shift
	if [ "$@" ]; then
		echo "PASS $check_name"
	else
		echo "FAIL $check_name ($*)"
		result=FAIL
	fi
}

# The files are played as often as they say, and the last picture stays.
move loop-none loop-none 3000
move loop-2 loop-2 3000
verdict loop-none-count "$(counter loop-none image.frames.count)" -eq 1
verdict loop-none-end "$(pixel loop-none)" = "0 255 0"
verdict loop-2-count "$(counter loop-2 image.frames.count)" -eq 5
verdict loop-2-end "$(pixel loop-2)" = "0 255 0"

# A picture that goes on for ever, and no layout made for its frames.
move red-green red-green 3000
move one one 3000
frames=$(counter red-green image.frames.count)
verdict red-green-count "$frames" -ge 4
verdict red-green-count-most "$frames" -le 11
verdict red-green-layout "$(counter red-green layout.count)" -le $(($(counter one layout.count) + 1))
verdict one-still "$(counter one image.frames.count)" -eq 0

# Out of the viewport, or not shown, it does not move; scrolled to, it does.
move below below 3000
move none none 3000
move scrolled scrolled 3000
verdict below-still "$(counter below image.frames.count)" -eq 0
verdict none-still "$(counter none image.frames.count)" -eq 0
verdict scrolled-moves "$(counter scrolled image.frames.count)" -ge 1

# In a frame of the page, and named by a style.
move frame frame 3000
move background background 3000
verdict frame-moves "$(counter frame image.frames.count)" -ge 1
verdict background-moves "$(counter background image.frames.count)" -ge 1

# A page its user cannot see stands still, and goes on from there once it is seen again (a picture that is played three
# times, looked at before its first frame's time is over).
move hidden-off loop-2 200 "--steps=wait:4000"
move hidden loop-2 200 "--steps=show:0;wait:4000"
move hidden-seen loop-2 200 "--steps=show:0;wait:1000;show:1;wait:4000"
verdict hidden-off "$(pixel hidden-off)" = "0 255 0"
verdict hidden-still "$(pixel hidden)" = "255 0 0"
verdict hidden-goes-on "$(pixel hidden-seen)" = "0 255 0"

# With no drawing thread the first frame stays.
empty still
timeout 60 "$browser" --render --stats --width=320 --height=200 --output="$work/still.ppm" "http://127.0.0.1:$port/red-green.html" > "$work/still.out" 2>&1 ||
	{ echo "still: the program failed"; result=FAIL; }
verdict still-first "$(pixel still)" = "255 0 0"
verdict still-count "$(counter still image.frames.count)" -eq 0

# The frames of moving pictures leave a later picture's decoding its turn, with one decode thread.
empty later
BROWSER_DECODE_WORKERS=1 timeout 60 "$browser" --run --threads --stats --settle-ms=3000 --width=320 --height=200 --output="$work/later.ppm" \
	"http://127.0.0.1:$port/later.html" > "$work/later.out" 2>&1 || { echo "later: the program failed"; result=FAIL; }
verdict later-load "$(grep -o 'RES .*' "$work/later.out")" = "RES fast"
verdict later-moves "$(counter later image.frames.count)" -ge 1

# An animated PNG and an animated WebP end on their last frames.
if [ "$png" -eq 1 ]; then
	move default default 3000
	verdict default-end "$(pixel default)" = "0 0 255"
	verdict default-count "$(counter default image.frames.count)" -eq 3
fi
move webp webp 3000
verdict webp-end "$(pixel webp)" = "127 127 255"
verdict webp-count "$(counter webp image.frames.count)" -eq 8

# A script's canvas, ImageBitmap and pattern have the first frame, whatever the page shows.
if [ "$png" -eq 1 ]; then
	move canvas canvas 4000
	red="255,0,0,255 255,0,0,255 255,0,0,255"
	green="0,255,0,255 0,255,0,255 0,255,0,255"
	verdict canvas-first "$(grep -o 'RES .*' "$work/canvas.out")" = "RES 0:$red|1:$green|2:$red"
	verdict canvas-moves "$(counter canvas image.frames.count)" -ge 4
fi

# With a GPU, a small picture that moves for a long while takes its place of the atlas again (not checked when the
# run draws no frame with the GPU).
move gpu-moving tiny-fast 12000 --gpu-first
move gpu-still one 12000 --gpu-first
if [ "$(counter gpu-moving gpu.atlas.upload.bytes)" -gt "$(counter gpu-still gpu.atlas.upload.bytes)" ]; then
	verdict gpu-moves "$(counter gpu-moving image.frames.count)" -ge 10
	verdict gpu-atlas "$(counter gpu-moving gpu.atlas.resets.count)" -le $(($(counter gpu-still gpu.atlas.resets.count) + 1))
else
	echo "SKIP gpu-atlas (no frame drawn with a GPU)"
fi

echo "$name: $result"
[ "$result" = PASS ]
