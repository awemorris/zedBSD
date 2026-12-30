#!/bin/sh
# Checks patterns of canvas 2D that a canvas keeps as what it samples
# (BROWSER_CANVAS_FILLS=on), for the GPU to read from the picture itself:
#   - a pattern painted over the whole canvas every frame, made once or anew
#     each frame from the same picture, is recorded, not settled into pixels,
#     and sends its picture to the GPU once;
#   - a canvas drawn wholly by an opaque pattern records again after a
#     getImageData;
#   - a record drawn on the CPU is, pixel for pixel, the picture the drawing
#     into pixels makes, through every repetition, transform, smoothing,
#     alpha, shape and clip of the scenes;
#   - the GPU's picture is within 10 of each channel of the CPU's, but beside
#     a hard edge;
#   - a pattern stays as it was when its picture is drawn on, resized or
#     closed;
#   - a picture too large to point at, and numbers too large to sample in
#     single precision, draw right.
# Last line: browser-canvas-pattern-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-pattern-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-pattern-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-pattern.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
failed=0

# The pictures the pages draw: squares of colors, some half transparent, with
# a hole, and opaque ones.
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
function solid(w, h) {
  var o = new OffscreenCanvas(w, h), p = o.getContext('2d');
  for (var i = 0; i < w; i += 6)
    for (var j = 0; j < h; j += 6) { p.fillStyle = 'rgb(' + ((i * 5) % 256) + ',' + ((j * 7) % 256) + ',' + ((i + j) % 256) + ')'; p.fillRect(i, j, 6, 6); }
  return o;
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

# A pattern over the whole canvas in each of eight frames, made once, or anew
# each frame from a picture drawn once.
page full "var x = canvas(600, 400), b = picture(48, 48, 1), p = x.createPattern(b, 'repeat'), n = 0;
function f() { x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); x.fillStyle = p; x.fillRect(0, 0, 600, 400); if (++n < 8) setTimeout(f, 60); }
f();"
page each "var x = canvas(600, 400), o = new OffscreenCanvas(48, 48), n = 0;
paint(o.getContext('2d'), 48, 48, 1, 6);
function f() { x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); x.fillStyle = x.createPattern(o, 'repeat'); x.fillRect(0, 0, 600, 400); if (++n < 8) setTimeout(f, 60); }
f();"
page opaque "var x = canvas(600, 400), o = solid(48, 48), n = 0;
function f() { x.fillStyle = x.createPattern(o, 'repeat'); x.fillRect(0, 0, 600, 400); if (n === 0) x.getImageData(0, 0, 1, 1); if (++n < 8) setTimeout(f, 60); }
f();"

# Every repetition, transform, smoothing, alpha, shape and clip, one canvas each.
page scenes "var b = picture(48, 48, 1), s = solid(30, 24);
function at(x, how, m) { var p = x.createPattern(b, how); if (m) p.setTransform(new DOMMatrix(m)); x.fillStyle = p; return p; }
var draws = [
  function(x) { at(x, 'repeat'); x.fillRect(0, 0, 200, 150); },
  function(x) { at(x, 'repeat-x'); x.fillRect(0, 0, 200, 150); at(x, 'repeat-y', [1, 0, 0, 1, 130, 0]); x.fillRect(100, 40, 100, 100); },
  function(x) { at(x, 'no-repeat'); x.fillRect(0, 0, 200, 150); at(x, 'no-repeat', [1, 0, 0, 1, 90.5, 60.25]); x.fillRect(60, 30, 120, 100); },
  function(x) { at(x, 'repeat', [1, 0, 0, 1, 7.5, -3.25]); x.fillRect(5, 5, 90, 60); at(x, 'repeat', [0.8, 0.6, -0.6, 0.8, 30, 40]); x.fillRect(100, 5, 90, 60); at(x, 'repeat', [0.7, 0, 0, 0.7, 2, 2]); x.fillRect(5, 80, 90, 60); at(x, 'repeat', [3, 0, 0, 3, 0, 0]); x.fillRect(100, 80, 90, 60); },
  function(x) { x.translate(100, 75); x.rotate(0.4); at(x, 'repeat'); x.fillRect(-80, -50, 160, 100); },
  function(x) { x.imageSmoothingEnabled = false; at(x, 'repeat', [3, 0, 0, 3, 1.5, 0.5]); x.fillRect(0, 0, 200, 150); },
  function(x) { x.globalAlpha = 0.5; at(x, 'repeat'); x.beginPath(); x.arc(60, 70, 50, 0, 7); x.fill(); x.strokeStyle = x.fillStyle; x.lineWidth = 18; x.beginPath(); x.moveTo(20, 10); x.lineTo(180, 140); x.stroke(); x.font = 'bold 60px sans-serif'; x.fillText('Pat', 90, 60); },
  function(x) { x.beginPath(); x.arc(100, 75, 60, 0, 7); x.clip(); at(x, 'repeat', [1.25, 0, 0, 1.25, 0, 0]); x.fillRect(0, 0, 200, 150); },
  function(x) { x.fillStyle = x.createPattern(s, 'repeat'); x.fillRect(10, 10, 180, 130); at(x, 'no-repeat', [2, 0, 0, 2, 40, 30]); x.fillRect(0, 0, 200, 150); },
  function(x) { at(x, 'repeat', [-1, 0, 0, 1, 0, 0]); x.fillRect(0, 0, 100, 150); at(x, 'repeat', [1, 0.3, -0.2, 1, 0, 0]); x.fillRect(100, 0, 100, 150); }
];
draws.forEach(function(d, i) {
  var x = canvas(200, 150, { alpha: i !== 2 });
  if (i % 2 === 0) { x.fillStyle = '#eee'; x.fillRect(0, 0, 200, 150); }
  d(x);
});"

# The pictures drawn on, resized and closed after their patterns were made.
page lifetime "var x = canvas(300, 200);
x.fillStyle = '#eee'; x.fillRect(0, 0, 300, 200);
var source = document.createElement('canvas'); source.width = 16; source.height = 16;
var s = source.getContext('2d');
s.fillStyle = '#c00'; s.fillRect(0, 0, 8, 16);
var a = x.createPattern(source, 'repeat'); s.fillStyle = '#00c'; s.fillRect(0, 0, 16, 8);
x.fillStyle = a; x.fillRect(0, 0, 90, 60);
var c = x.createPattern(source, 'repeat'); source.width = 8; s.fillStyle = '#0c0'; s.fillRect(0, 0, 4, 4);
x.fillStyle = c; x.fillRect(100, 0, 90, 60);
var b = picture(24, 24, 3), d = x.createPattern(b, 'repeat'); b.close(); x.fillStyle = d; x.fillRect(200, 0, 90, 60);
var self = x.createPattern(x.canvas, 'repeat'); x.fillStyle = '#000'; x.fillRect(20, 20, 40, 20);
x.save(); x.translate(0, 80); x.scale(0.4, 0.4); x.fillStyle = self; x.fillRect(0, 0, 700, 250); x.restore();"

# A picture longer than the record points at, and a pattern moved far.
page large "var x = canvas(600, 400), wide = picture(3000, 20, 2, 4), b = picture(32, 32, 1);
x.fillStyle = x.createPattern(wide, 'repeat'); x.fillRect(0, 0, 600, 200);
var p = x.createPattern(b, 'repeat'); p.setTransform(new DOMMatrix([1, 0, 0, 1, 1000000, 1000000])); x.fillStyle = p; x.fillRect(0, 200, 600, 200);"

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

# Recorded, not settled; each picture sent once; recording again after a read.
for one in full each; do
	render record on --render-gpu "$one" 600 400 "$work/$one.ppm"
	settles=$(stat_of "$work/$one.ppm.log" 'canvas\.settles\.count')
	passes=$(stat_of "$work/$one.ppm.log" 'gpu\.canvas\.passes\.count')
	upload=$(stat_of "$work/$one.ppm.log" 'gpu\.canvas\.upload\.bytes')
	[ "$settles" = 0 ] && [ "$passes" != 0 ] && [ "$upload" -lt 20000 ] || { echo "FAIL $one settles=$settles passes=$passes upload=$upload"; failed=1; }
done
render record on --render-gpu opaque 600 400 "$work/opaque.ppm"
settles=$(stat_of "$work/opaque.ppm.log" 'canvas\.settles\.count')
passes=$(stat_of "$work/opaque.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$settles" = 1 ] && [ "$passes" != 0 ] || { echo "FAIL opaque settles=$settles passes=$passes"; failed=1; }

# The record's pixels on the CPU against the drawing into pixels, and the GPU against both.
for one in "full 600 400" "each 600 400" "opaque 600 400" "scenes 800 450" "lifetime 300 200" "large 600 400"; do
	set -- $one
	render cpu on --render "$1" "$2" "$3" "$work/$1.cpu.ppm"
	render record on --render "$1" "$2" "$3" "$work/$1.record.ppm"
	cmp -s "$work/$1.cpu.ppm" "$work/$1.record.ppm" || { echo "FAIL $1: the record's pixels differ ($work/$1.cpu.ppm)"; failed=1; }
	render record on --render-gpu "$1" "$2" "$3" "$work/$1.gpu.ppm"
	near "$work/$1.cpu.ppm" "$work/$1.gpu.ppm" "$1 on the GPU"
done
records=$(stat_of "$work/scenes.record.ppm.log" 'canvas\.records\.count')
passes=$(stat_of "$work/scenes.gpu.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$records" != 0 ] && [ "$passes" != 0 ] || { echo "FAIL scenes records=$records passes=$passes"; failed=1; }

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
