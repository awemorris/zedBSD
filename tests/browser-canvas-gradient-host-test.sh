#!/bin/sh
# Checks the gradients of canvas 2D that a canvas keeps as what it paints
# from (BROWSER_CANVAS_FILLS=on), for the GPU to color:
#   - full and half canvas gradients are recorded, not settled into pixels,
#     and send only a ramp to the GPU;
#   - a canvas drawn wholly by an opaque gradient records again after a
#     getImageData;
#   - a record drawn on the CPU is, pixel for pixel, the picture the drawing
#     into pixels makes;
#   - the GPU's picture is within 10 of each channel of the CPU's, but beside
#     a hard edge of a gradient;
#   - more gradients than a record or a frame keeps draw right.
# Last line: browser-canvas-gradient-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-gradient-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-gradient-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-gradient.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
failed=0

# A page of one canvas of 600 by 400 drawn on eight frames by the code given.
frames() {
	# frames NAME CODE
	{
		printf '<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;background:#fff">\n'
		printf '<canvas id="c" width="600" height="400" style="display:block"></canvas>\n<script>\n'
		printf 'var x = document.getElementById("c").getContext("2d"), n = 0, g;\n'
		printf 'function f() { %s; if (++n < 8) setTimeout(f, 60); }\nf();\n</script>\n' "$2"
	} > "$work/$1.html"
}
linear='g = x.createLinearGradient(0, 0, 0, 400); g.addColorStop(0, "#8cf"); g.addColorStop(1, "#fff"); x.fillStyle = g'
frames full "x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); $linear; x.fillRect(0, 0, 600, 400)"
frames half "x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); $linear; x.fillRect(0, 0, 600, 200)"
frames read "$linear; x.fillRect(0, 0, 600, 400); if (n === 0) x.getImageData(0, 0, 1, 1)"
# Two hundred gradients of other stops each frame (more than a record keeps), and two hundred of the same.
frames many "x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); for (var i = 0; i < 200; i++) { g = x.createLinearGradient(0, 0, 0, 400); g.addColorStop(0, 'rgb(' + i + ',0,0)'); g.addColorStop(1, '#00f'); x.fillStyle = g; x.fillRect((i % 20) * 30, ((i / 20) | 0) * 40, 28, 38); }"
frames same "x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400); for (var i = 0; i < 200; i++) { $linear; x.fillRect((i % 20) * 30, ((i / 20) | 0) * 40, 28, 38); }"
# Three canvases with sixty gradients of other stops each: more ramps than a frame's band holds.
cat > "$work/three.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;background:#fff;font-size:0;line-height:0">
<script>
var list = [];
for (var c = 0; c < 3; c++) {
  var canvas = document.createElement('canvas');
  canvas.width = 600; canvas.height = 400;
  document.body.appendChild(canvas);
  list.push(canvas.getContext('2d'));
}
var n = 0;
function f() {
  list.forEach(function(x, c) {
    x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400);
    for (var i = 0; i < 60; i++) {
      var g = x.createLinearGradient(0, 0, 60, 65);
      g.addColorStop(0, 'rgb(' + (c * 80 + i) + ',' + (i * 4) + ',0)');
      g.addColorStop(1, '#00f');
      x.fillStyle = g;
      x.fillRect((i % 10) * 60, ((i / 10) | 0) * 65, 54, 60);
    }
  });
  if (++n < 4) setTimeout(f, 60);
}
f();
</script>
HTML

# Every kind of gradient on every kind of shape, with clips, transforms,
# the global alpha and an opaque canvas taken in turn, in two pages of twenty
# canvases (a frame holds no more than 32 canvases' pictures).
cat > "$work/scenes.js" <<'JS'
function stops(g, list) { list.forEach(function(s) { g.addColorStop(s[0], s[1]); }); return g; }
var plain = [[0, '#f00'], [0.5, '#0c0'], [1, '#00f']];
var GRADIENTS = [
  function(x) { return stops(x.createLinearGradient(40, 30, 150, 110), plain); },
  function(x) { return stops(x.createLinearGradient(0, 0, 200, 0), [[0, '#000'], [0.5, '#f80'], [0.5, '#08f'], [1, '#fff']]); },
  function(x) { return stops(x.createLinearGradient(20, 0, 180, 150), [[0, 'rgba(255,0,0,0.2)'], [1, 'rgba(0,0,255,0.9)']]); },
  function(x) { return stops(x.createConicGradient(0.6, 100, 70), [[0, '#f00'], [0.25, '#ff0'], [0.7, '#00f'], [1, '#f0f']]); },
  function(x) { return stops(x.createRadialGradient(100, 75, 10, 100, 75, 80), plain); },
  function(x) { return stops(x.createRadialGradient(40, 40, 15, 150, 100, 30), plain); },
  function(x) { return stops(x.createRadialGradient(70, 75, 20, 100, 75, 50), plain); },
  function(x) { return stops(x.createRadialGradient(90, 60, 0, 100, 75, 90), plain); },
  function(x) { return stops(x.createRadialGradient(50, 75, 40, 150, 75, 40), plain); },
  function(x) { return stops(x.createRadialGradient(100, 75, 0, 140, 75, 60), [[0, '#fff'], [1, '#000']]); }
];
var SHAPES = [
  function(x) { x.fillRect(5, 5, 190, 140); },
  function(x) { x.beginPath(); x.moveTo(10, 80); x.bezierCurveTo(40, -20, 160, 0, 190, 90); x.quadraticCurveTo(100, 170, 10, 80); x.fill(); },
  function(x) { x.font = 'bold 48px sans-serif'; x.fillText('Grad', 20, 60); x.fillText('ient', 40, 120); },
  function(x) { x.lineWidth = 16; x.beginPath(); x.moveTo(10, 20); x.lineTo(190, 130); x.arc(100, 75, 55, 0, 4); x.stroke(); }
];
function draw(gi, si, k) {
  var canvas = document.createElement('canvas');
  canvas.width = 200; canvas.height = 150;
  document.body.appendChild(canvas);
  var x = canvas.getContext('2d', { alpha: k % 7 !== 3 });
  if (k % 5 === 1) { x.beginPath(); x.arc(100, 75, 66, 0, 7); x.clip(); }
  if (k % 5 === 2) { x.beginPath(); x.rect(30, 20, 130, 100); x.clip(); }
  if (k % 4 === 1) x.setTransform(0.9, 0.3, -0.3, 0.9, 20, -20);
  if (k % 4 === 3) x.setTransform(1.3, 0, 0, 0.7, -20, 20);
  if (k % 3 === 1) x.globalAlpha = 0.5;
  var g = GRADIENTS[gi](x);
  x.fillStyle = g; x.strokeStyle = g;
  SHAPES[si](x);
  if (k % 9 === 4) {
    g.addColorStop(0.3, '#000');
    x.fillRect(60, 50, 40, 30);
  }
}
var k = FIRST * SHAPES.length;
for (var gi = FIRST; gi < FIRST + 5; gi++)
  for (var si = 0; si < SHAPES.length; si++)
    draw(gi, si, k++);
JS
for one in "scenes-a 0" "scenes-b 5"; do
	set -- $one
	{
		printf '<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;background:#fff;width:800px;font-size:0;line-height:0">\n'
		printf '<script>\nvar FIRST = %s;\n' "$2"
		cat "$work/scenes.js"
		printf '</script>\n'
	} > "$work/$1.html"
done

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

# Recorded, not settled; only the ramp sent; recording again after a read.
render record on --render-gpu full 600 400 "$work/full.ppm"
settles=$(stat_of "$work/full.ppm.log" 'canvas\.settles\.count')
passes=$(stat_of "$work/full.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$settles" = 0 ] && [ "$passes" != 0 ] || { echo "FAIL full settles=$settles passes=$passes"; failed=1; }
render record on --render-gpu half 600 400 "$work/half.ppm"
upload=$(stat_of "$work/half.ppm.log" 'gpu\.canvas\.upload\.bytes')
passes=$(stat_of "$work/half.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$passes" != 0 ] && [ "$upload" -lt 20000 ] || { echo "FAIL half upload=$upload passes=$passes"; failed=1; }
render record on --render-gpu read 600 400 "$work/read.ppm"
settles=$(stat_of "$work/read.ppm.log" 'canvas\.settles\.count')
passes=$(stat_of "$work/read.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$settles" = 1 ] && [ "$passes" != 0 ] || { echo "FAIL read settles=$settles passes=$passes"; failed=1; }
render record on --render-gpu same 600 400 "$work/same.ppm"
settles=$(stat_of "$work/same.ppm.log" 'canvas\.settles\.count')
[ "$settles" = 0 ] || { echo "FAIL same settles=$settles"; failed=1; }

# The record's pixels on the CPU against the drawing into pixels, and the GPU against both.
for one in "scenes-a 800 750" "scenes-b 800 750" "full 600 400" "half 600 400" "read 600 400" "many 600 400" "same 600 400" "three 1800 400"; do
	set -- $one
	render cpu on --render "$1" "$2" "$3" "$work/$1.cpu.ppm"
	render record on --render "$1" "$2" "$3" "$work/$1.record.ppm"
	cmp -s "$work/$1.cpu.ppm" "$work/$1.record.ppm" || { echo "FAIL $1: the record's pixels differ ($work/$1.cpu.ppm)"; failed=1; }
	render record on --render-gpu "$1" "$2" "$3" "$work/$1.gpu.ppm"
	near "$work/$1.cpu.ppm" "$work/$1.gpu.ppm" "$1 on the GPU"
done
for one in scenes-a scenes-b; do
	records=$(stat_of "$work/$one.record.ppm.log" 'canvas\.records\.count')
	settles=$(stat_of "$work/$one.record.ppm.log" 'canvas\.settles\.count')
	passes=$(stat_of "$work/$one.gpu.ppm.log" 'gpu\.canvas\.passes\.count')
	[ "$records" = 20 ] && [ "$settles" = 0 ] && [ "$passes" = 20 ] || { echo "FAIL $one records=$records settles=$settles passes=$passes"; failed=1; }
done

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
