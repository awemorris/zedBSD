#!/bin/sh
# Checks drawImage of canvas 2D that a canvas keeps as what it draws from
# (BROWSER_CANVAS_FILLS=on), for the GPU to sample from the picture itself:
#   - a small picture drawn many times, and a picture as large as the canvas
#     drawn every frame, are recorded, not settled into pixels, and are sent
#     to the GPU once;
#   - so is one drawn under a stretch of the drawing (scale), which makes the
#     picture that drawing at the stretched rectangle makes;
#   - so are pictures drawn turned, or in a clip of another shape, whose
#     pixels are not sent again with each frame;
#   - a record drawn on the CPU is, pixel for pixel, the picture the drawing
#     into pixels makes, through every size, place, source part, smoothing,
#     alpha, clip and compositing of the scenes;
#   - the GPU's picture is within 10 of each channel of the CPU's, but beside
#     a hard edge;
#   - a picture drawn stays as it was when its source is drawn on, resized,
#     closed or replaced;
#   - more pictures, or larger ones, than a record or the GPU keeps draw right.
# Last line: browser-canvas-pictures-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-pictures-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-pictures-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-pictures.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
failed=0

# The pictures the pages draw: squares of colors, some half transparent, with
# a hole.
cat > "$work/picture.js" <<'JS'
function paint(p, w, h, seed, step) {
  for (var i = 0; i < w; i += step)
    for (var j = 0; j < h; j += step) {
      var a = ((i + j) / step) % 3 === 0 ? 0.5 : 1;
      p.fillStyle = 'rgba(' + ((i * 5 + seed * 40) % 256) + ',' + ((j * 5) % 256) + ',' + ((i + j + seed * 90) % 256) + ',' + a + ')';
      p.fillRect(i, j, step, step);
    }
  p.clearRect(w / 3 | 0, h / 3 | 0, w / 6 | 0, h / 6 | 0);
}
function picture(w, h, seed, step) {
  var o = new OffscreenCanvas(w, h);
  paint(o.getContext('2d'), w, h, seed, step || 6);
  return o.transferToImageBitmap();
}
function url(w, h, seed) {
  var c = document.createElement('canvas');
  c.width = w; c.height = h;
  paint(c.getContext('2d', { willReadFrequently: true }), w, h, seed, 6);
  return c.toDataURL();
}
function canvas(w, h, options) {
  var c = document.createElement('canvas');
  c.width = w; c.height = h;
  document.body.appendChild(c);
  return c.getContext('2d', options);
}
JS

page() {
	# page NAME SCRIPT
	{
		printf '<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;background:#fff;width:800px;font-size:0;line-height:0">\n<script>\n'
		cat "$work/picture.js"
		printf '%s\n</script>\n' "$2"
	} > "$work/$1.html"
}

# A small picture drawn 120 times in each of eight frames, and a picture as
# large as the canvas drawn under a rectangle in each.
page small "var x = canvas(600, 400), b = picture(48, 48, 1), n = 0;
function f() { x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); for (var i = 0; i < 120; i++) x.drawImage(b, (i % 12) * 50, ((i / 12) | 0) * 40); if (++n < 8) setTimeout(f, 60); }
f();"
for one in "scaled x.scale(1.25,1.25); 40 32 36" "stretched ; 50 40 45"; do
	set -- $one
	page "$1" "var x = canvas(600, 400), b = picture(48, 48, 1), n = 0;
function f() { x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); x.save(); $2 for (var i = 0; i < 120; i++) x.drawImage(b, (i % 12) * $3, ((i / 12) | 0) * $4, $5, $5); x.restore(); if (++n < 8) setTimeout(f, 60); }
f();"
done
page large "var x = canvas(600, 400), img = new Image(), n = 0;
function f() { x.drawImage(img, 0, 0); x.fillStyle = '#000'; x.fillRect(10 + n * 20, 10, 15, 15); if (++n < 8) setTimeout(f, 60); }
img.onload = f; img.src = url(600, 400, 2);"

# Every size, place, source part, smoothing, alpha, clip and compositing, one
# canvas each.
page scenes "var small = picture(48, 48, 1), odd = picture(37, 29, 3, 4);
var img = new Image();
var draws = [
  function(x) { x.drawImage(small, 0, 0); x.drawImage(small, 60, 10.5); x.drawImage(small, 120.25, 20); x.drawImage(odd, -10, 70); x.drawImage(odd, 185, 135); x.drawImage(img, 30, 60); },
  function(x) { x.drawImage(small, 5, 5, 72, 72); x.drawImage(odd, 80.3, 5.7, 111, 87); x.drawImage(small, 5, 80, 33.6, 33.6); x.drawImage(small, 45, 100, 24, 24); x.drawImage(img, 90, 95, 90, 50); x.drawImage(odd, 0, 0, 37, 29, 75, 130, 18.5, 14.5); },
  function(x) { x.drawImage(small, 8, 8, 20, 20, 10, 10, 60, 60); x.drawImage(small, -10, -10, 30, 30, 80, 10, 45, 45); x.drawImage(small, 40, 40, 30, 30, 130, 10, 45, 45); x.drawImage(odd, 3.5, 2.25, 20.5, 15.5, 10.5, 80.5, 80.2, 60.6); x.drawImage(odd, 30, 20, -20, -15, 180, 140, -70, -50); },
  function(x) { x.imageSmoothingEnabled = false; x.drawImage(small, 5, 5, 144, 144); x.drawImage(odd, 155, 5, 40, 87); x.drawImage(odd, 3, 2, 10, 10, 151.5, 100.25, 33, 33); },
  function(x) { x.globalAlpha = 0.5; x.drawImage(small, 5, 5); x.drawImage(small, 30, 30, 96, 96); x.translate(3.5, 7.25); x.drawImage(odd, 100, 40, 74, 58); x.drawImage(small, 0.5, 100, 0.4, 30); x.drawImage(small, 20, 100, 30, 0.6); },
  function(x) { x.save(); x.beginPath(); x.rect(20, 15, 130, 100); x.clip(); x.drawImage(small, 0, 0, 120, 120); x.drawImage(odd, 100.5, 60); x.restore(); x.drawImage(small, 140.5, 90.5); },
  function(x) { x.drawImage(img, 0, 0); x.globalCompositeOperation = 'multiply'; x.drawImage(small, 20, 20, 80, 80); x.globalCompositeOperation = 'destination-over'; x.drawImage(small, 90, 50, 80, 80); x.globalCompositeOperation = 'source-over'; x.drawImage(odd, 60, 60); },
  function(x) { x.drawImage(small, 10, 10, 90, 90); x.fillStyle = 'rgba(0,128,0,0.5)'; x.fillRect(40, 40, 90, 60); x.drawImage(odd, 50, 50, 74, 58); x.clearRect(60, 60, 20, 20); x.drawImage(small, 62, 62); }
];
img.onload = function() {
  draws.forEach(function(d, i) {
    var x = canvas(200, 150, { alpha: i !== 2 });
    if (i % 2 === 0) { x.fillStyle = '#eee'; x.fillRect(0, 0, 200, 150); }
    d(x);
  });
};
img.src = url(52, 44, 4);"

# The sources drawn on, resized, closed and replaced after they were drawn.
page lifetime "var x = canvas(300, 200), a = picture(48, 48, 1);
x.fillStyle = '#eee'; x.fillRect(0, 0, 300, 200);
x.drawImage(a, 0, 0); a.close();
var source = document.createElement('canvas'); source.width = 48; source.height = 48;
var s = source.getContext('2d');
s.fillStyle = '#c00'; s.fillRect(0, 0, 48, 48); x.drawImage(source, 60, 0);
s.fillStyle = '#00c'; s.fillRect(0, 0, 24, 48); x.drawImage(source, 120, 0);
source.width = 32; s.fillStyle = '#0c0'; s.fillRect(4, 4, 8, 8); x.drawImage(source, 180, 0);
var o = new OffscreenCanvas(40, 40), p = o.getContext('2d');
paint(p, 40, 40, 5, 8); x.drawImage(o, 0, 60); p.fillStyle = '#000'; p.fillRect(0, 0, 20, 20); x.drawImage(o, 60, 60);
var b = o.transferToImageBitmap(); x.drawImage(b, 120, 60); p.fillStyle = '#f0f'; p.fillRect(0, 0, 40, 40); x.drawImage(b, 180, 60); b.close();
var img = new Image(), step = 0;
img.onload = function() {
  x.drawImage(img, step * 60, 120);
  if (++step < 3) img.src = url(48, 48, step + 6);
  else { x.drawImage(img, 180, 120, 96, 72); img.removeAttribute('src'); }
};
document.body.appendChild(img); img.style.width = '1px'; img.style.height = '1px';
img.src = url(48, 48, 6);"

# More different pictures than a record keeps, many parts of a picture as large
# as one it keeps, and three canvases whose pictures do not all fit the GPU's
# place.
page many "var x = canvas(600, 400), list = [], n = 0;
for (var i = 0; i < 2000; i++) list.push(picture(8, 8, i, 4));
function f() { x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); for (var i = n * 200; i < n * 200 + 200; i++) x.drawImage(list[i], (i % 20) * 30 + 1, (((i % 200) / 20) | 0) * 40 + n, 24, 24); if (++n < 10) setTimeout(f, 30); }
f();"
page parts "var x = canvas(600, 400), big = picture(4096, 4096, 2, 512), n = 0;
function f() { x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); for (var i = 0; i < 100; i++) { var k = n * 100 + i; x.drawImage(big, (k % 40) * 100 + 500, ((k / 40) | 0) * 100 + 500, 40, 30, (i % 10) * 60, ((i / 10) | 0) * 40, 40, 30); } if (++n < 10) setTimeout(f, 30); }
f();"
page three "var list = [], pictures = [], n = 0;
for (var c = 0; c < 3; c++) { list.push(canvas(1024, 1024)); pictures.push([picture(1000, 1000, c * 2, 125), picture(1000, 1000, c * 2 + 1, 125)]); }
function f() { list.forEach(function(x, c) { x.fillStyle = '#fff'; x.fillRect(0, 0, 1024, 1024); x.drawImage(pictures[c][0], 0, 0); x.drawImage(pictures[c][1], 20.5, 20.5); }); if (++n < 4) setTimeout(f, 60); }
f();"

# A small picture drawn turned 60 times in each of eight frames, and 60 times
# inside a round clip.
page turned "var x = canvas(600, 400), b = picture(48, 48, 1), n = 0;
function f() { x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); for (var i = 0; i < 60; i++) { x.save(); x.translate((i % 10) * 60 + 30, ((i / 10) | 0) * 60 + 30); x.rotate(i / 9 + n / 5); x.drawImage(b, -24, -24); x.restore(); } if (++n < 8) setTimeout(f, 60); }
f();"
page round "var x = canvas(600, 400), b = picture(48, 48, 1), n = 0;
function f() { x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); x.save(); x.beginPath(); x.arc(300, 200, 190, 0, 7); x.clip(); for (var i = 0; i < 60; i++) x.drawImage(b, (i % 10) * 60 + n, ((i / 10) | 0) * 60 + 20); x.restore(); if (++n < 8) setTimeout(f, 60); }
f();"

# Turned, skewed, mirrored, cut from a fractional part, unsmoothed, faded,
# clipped round and reduced from a large picture, one canvas each.
page turns "var small = picture(48, 48, 1), odd = picture(37, 29, 3, 4);
var img = new Image();
var draws = [
  function(x) { x.translate(100, 75); x.rotate(0.4); x.drawImage(small, -60, -40); x.rotate(1.3); x.drawImage(odd, 10, -5, 74, 58); },
  function(x) { x.transform(1, 0.3, -0.2, 1, 20, 5); x.drawImage(small, 10, 10, 96, 96); x.drawImage(odd, 100.5, 40.25); },
  function(x) { x.scale(-1, 1); x.drawImage(small, -190, 10, 96, 96); x.drawImage(odd, -80, 60, 74, 58); },
  function(x) { x.translate(10, 10); x.rotate(0.2); x.drawImage(odd, 3.5, 2.25, 20.5, 15.5, 0, 0, 160.5, 120.25); },
  function(x) { x.imageSmoothingEnabled = false; x.translate(100, 0); x.rotate(0.7); x.drawImage(small, 0, 0, 144, 144); },
  function(x) { x.globalAlpha = 0.5; x.translate(60, 0); x.rotate(0.5); x.drawImage(small, 0, 0, 96, 96); x.drawImage(odd, 40, 40, 111, 87); },
  function(x) { x.beginPath(); x.arc(100, 75, 70, 0, 7); x.clip(); x.drawImage(small, 20, 10, 96, 96); x.translate(150, 40); x.rotate(1.1); x.drawImage(odd, 0, 0, 74, 58); },
  function(x) { x.translate(100, 75); x.rotate(-0.3); x.drawImage(img, -75, -56, 150, 112); }
];
img.onload = function() {
  draws.forEach(function(d, i) {
    var x = canvas(200, 150);
    if (i % 2 === 0) { x.fillStyle = '#eee'; x.fillRect(0, 0, 200, 150); }
    d(x);
  });
};
img.src = url(320, 240, 4);"

render() {
	# render MODE FILLS RENDERER PAGE WIDTH HEIGHT OUTPUT
	BROWSER_CANVAS=$1 BROWSER_CANVAS_FILLS=$2 timeout 300 "$browser" "$3" --stats --output="$7" --width="$5" --height="$6" --settle-ms=3000 "$work/$4.html" > "$7.log" 2>&1 || { echo "FAIL render $4 $1 $3 (see $7.log)"; failed=1; }
}

stat_of() {
	# stat_of LOG NAME: the last value of a count (0 when it was never printed)
	value=$(grep -ao "$2=[0-9]*" "$1" | tail -1 | sed 's/.*=//')
	echo "${value:-0}"
}

# The picture of a drawing against the reference: every channel within a
# limit.  The pixels beside a hard edge (two stops at one offset, a conic's
# start, the boundary of a radial's cone, a shape's edge), where the
# reference jumps within a pixel, may differ; where it changes by more than
# the limit but less than a jump, the picture must match one of the pixels
# around.
near() {
	# near REFERENCE PICTURE LABEL
	/usr/bin/python3 -I - "$1" "$2" "$3" <<'PY' || failed=1
import sys

def load(path):
    data = open(path, 'rb').read()
    parts = data.split(b'\n', 3)
    width, height = map(int, parts[1].split())
    return width, height, parts[3]

first = load(sys.argv[1])
second = load(sys.argv[2])
if first[:2] != second[:2]:
    print('FAIL %s: sizes differ' % sys.argv[3])
    sys.exit(1)
width, height, a = first
b = second[2]
limit = 10
bad = 0
worst = 0
for y in range(height):
    row = y * width * 3
    if a[row:row + width * 3] == b[row:row + width * 3]:
        continue
    for x in range(width):
        at = row + x * 3
        off = max(abs(a[at + c] - b[at + c]) for c in range(3))
        if off <= limit:
            continue
        around = [((y + dy) * width + x + dx) * 3 for dy in (-1, 0, 1) for dx in (-1, 0, 1)
                  if 0 <= x + dx < width and 0 <= y + dy < height]
        change = max(max(a[p + c] for p in around) - min(a[p + c] for p in around) for c in range(3))
        if change > 64:
            continue
        if change > limit and any(max(abs(a[p + c] - b[at + c]) for c in range(3)) <= limit for p in around):
            continue
        bad += 1
        worst = max(worst, off)
if bad:
    print('FAIL %s: %d pixels differ by more than %d (worst %d)' % (sys.argv[3], bad, limit, worst))
    sys.exit(1)
PY
}

# Recorded, not settled; each picture sent once.
render record on --render-gpu small 600 400 "$work/small.ppm"
settles=$(stat_of "$work/small.ppm.log" 'canvas\.settles\.count')
passes=$(stat_of "$work/small.ppm.log" 'gpu\.canvas\.passes\.count')
upload=$(stat_of "$work/small.ppm.log" 'gpu\.canvas\.upload\.bytes')
[ "$settles" = 0 ] && [ "$passes" != 0 ] && [ "$upload" -lt 20000 ] || { echo "FAIL small settles=$settles passes=$passes upload=$upload"; failed=1; }
render record on --render-gpu scaled 600 400 "$work/scaled.ppm"
settles=$(stat_of "$work/scaled.ppm.log" 'canvas\.settles\.count')
passes=$(stat_of "$work/scaled.ppm.log" 'gpu\.canvas\.passes\.count')
upload=$(stat_of "$work/scaled.ppm.log" 'gpu\.canvas\.upload\.bytes')
[ "$settles" = 0 ] && [ "$passes" != 0 ] && [ "$upload" -lt 20000 ] || { echo "FAIL scaled settles=$settles passes=$passes upload=$upload"; failed=1; }
for one in "turned 400000" "round 300000"; do
	set -- $one
	render record on --render-gpu "$1" 600 400 "$work/$1.ppm"
	settles=$(stat_of "$work/$1.ppm.log" 'canvas\.settles\.count')
	passes=$(stat_of "$work/$1.ppm.log" 'gpu\.canvas\.passes\.count')
	upload=$(stat_of "$work/$1.ppm.log" 'gpu\.canvas\.upload\.bytes')
	bytes=$(stat_of "$work/$1.ppm.log" 'canvas\.record\.bytes')
	[ "$settles" = 0 ] && [ "$passes" != 0 ] && [ "$upload" -lt "$2" ] || { echo "FAIL $1 settles=$settles passes=$passes upload=$upload record=$bytes"; failed=1; }
done
render cpu on --render scaled 600 400 "$work/scaled.cpu.ppm"
render cpu on --render stretched 600 400 "$work/stretched.cpu.ppm"
cmp -s "$work/scaled.cpu.ppm" "$work/stretched.cpu.ppm" || { echo "FAIL scaled: another picture than the stretched rectangle's"; failed=1; }
render record on --render-gpu large 600 400 "$work/large.ppm"
settles=$(stat_of "$work/large.ppm.log" 'canvas\.settles\.count')
passes=$(stat_of "$work/large.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$settles" = 0 ] && [ "$passes" != 0 ] || { echo "FAIL large settles=$settles passes=$passes"; failed=1; }

# The record's pixels on the CPU against the drawing into pixels, and the GPU against both.
for one in "small 600 400" "large 600 400" "turned 600 400" "round 600 400" "turns 800 300" "scenes 800 300" "lifetime 800 201" "many 600 400" "parts 600 400" "three 1024 3072"; do
	set -- $one
	render cpu on --render "$1" "$2" "$3" "$work/$1.cpu.ppm"
	render record on --render "$1" "$2" "$3" "$work/$1.record.ppm"
	cmp -s "$work/$1.cpu.ppm" "$work/$1.record.ppm" || { echo "FAIL $1: the record's pixels differ ($work/$1.cpu.ppm)"; failed=1; }
	render record on --render-gpu "$1" "$2" "$3" "$work/$1.gpu.ppm"
	near "$work/$1.cpu.ppm" "$work/$1.gpu.ppm" "$1 on the GPU"
done
records=$(stat_of "$work/turns.record.ppm.log" 'canvas\.records\.count')
passes=$(stat_of "$work/turns.gpu.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$records" != 0 ] && [ "$passes" != 0 ] || { echo "FAIL turns records=$records passes=$passes"; failed=1; }
records=$(stat_of "$work/scenes.record.ppm.log" 'canvas\.records\.count')
passes=$(stat_of "$work/scenes.gpu.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$records" != 0 ] && [ "$passes" != 0 ] || { echo "FAIL scenes records=$records passes=$passes"; failed=1; }

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
