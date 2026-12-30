#!/bin/sh
# Checks the drawings of canvas 2D with a shadow, a filter or a compositing
# mode that changes only where the shape is, which a canvas keeps as what it
# draws from (BROWSER_CANVAS_FILLS=on) rather than draw into pixels:
#   - cards with a shadow, light added by lighter and holes cut by
#     destination-out are recorded, not settled into pixels;
#   - a record drawn on the CPU is, within 2 of each channel, the picture the
#     drawing into pixels makes, through source-over, source-atop,
#     destination-over, destination-out, lighter, xor and multiply, on
#     transparent and opaque canvases, with shadows, filters and round clips;
#   - the GPU's picture is within 10 of each channel of the CPU's, but beside
#     a hard edge;
#   - more shadows than a record keeps draw it into pixels, the picture the
#     same.
# Last line: browser-canvas-modes-gpu-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-modes-gpu-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-modes-gpu-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-modes-gpu.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
failed=0

cat > "$work/canvas.js" <<'JS'
function canvas(w, h, options) {
  var c = document.createElement('canvas');
  c.width = w; c.height = h;
  document.body.appendChild(c);
  return c.getContext('2d', options);
}
function picture() {
  var o = new OffscreenCanvas(60, 40), p = o.getContext('2d');
  for (var i = 0; i < 60; i += 10)
    for (var j = 0; j < 40; j += 10) {
      p.fillStyle = 'rgba(' + (i * 4) + ',' + (j * 6) + ',200,' + ((i + j) % 30 ? 1 : 0.6) + ')';
      p.fillRect(i, j, 10, 10);
    }
  return o.transferToImageBitmap();
}
JS

page() {
	# page NAME SCRIPT
	{
		printf '<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;background:#fff;width:800px;font-size:0;line-height:0">\n<script>\n'
		cat "$work/canvas.js"
		printf '%s\n</script>\n' "$2"
	} > "$work/$1.html"
}

# Cards with a shadow and lines of text, drawn anew in each of eight frames.
page shadow "var x = canvas(600, 400), n = 0;
function f() {
  x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400);
  x.save(); x.shadowBlur = 8; x.shadowColor = 'rgba(0,0,0,0.5)'; x.shadowOffsetX = 2; x.shadowOffsetY = 3;
  for (var i = 0; i < 6; i++) { x.fillStyle = '#' + ['9cf', 'fc9', 'c9f'][i % 3]; x.fillRect(20 + (i % 3) * 190 + n, 20 + ((i / 3) | 0) * 90, 110, 60); }
  x.restore(); x.fillStyle = '#222'; x.font = '14px sans-serif';
  for (var i = 0; i < 10; i++) x.fillText('line ' + i + ' of frame ' + n, 30, 220 + i * 18);
  if (++n < 8) setTimeout(f, 60);
}
f();"

# Light added over black.
page light "var x = canvas(600, 400), n = 0;
function f() {
  x.globalCompositeOperation = 'source-over'; x.fillStyle = '#000'; x.fillRect(0, 0, 600, 400);
  x.globalCompositeOperation = 'lighter';
  for (var i = 0; i < 60; i++) { x.fillStyle = 'rgba(' + (i * 4) + ',80,' + (255 - i * 4) + ',0.4)'; x.fillRect((i % 12) * 45 + n * 3, ((i / 12) | 0) * 45, 50, 40); }
  if (++n < 4) setTimeout(f, 60);
}
f();"

# Holes cut out of rectangles.
page eraser "var x = canvas(600, 400), n = 0;
function f() {
  x.globalCompositeOperation = 'source-over'; x.fillStyle = '#eee'; x.fillRect(0, 0, 600, 400);
  x.fillStyle = '#283'; x.fillRect(20, 20, 260, 360); x.fillStyle = '#c33'; x.fillRect(300, 40, 280, 300);
  x.globalCompositeOperation = 'destination-out';
  for (var i = 0; i < 10; i++) { x.beginPath(); x.arc(40 + i * 55 + n * 4, 60 + (i % 3) * 110, 25, 0, 7); x.fill(); }
  if (++n < 4) setTimeout(f, 60);
}
f();"

# Seven modes on transparent and opaque canvases: rectangles, a circle, text
# and a picture, half of them under a round clip, a shadow and a filter.
page scenes "var b = picture();
['source-over', 'source-atop', 'destination-over', 'destination-out', 'lighter', 'xor', 'multiply'].forEach(function(mode, m) {
  [true, false].forEach(function(alpha) {
    var x = canvas(200, 150, { alpha: alpha });
    if (alpha) { x.fillStyle = 'rgba(200,220,255,0.8)'; x.fillRect(10, 10, 130, 100); }
    else { x.fillStyle = '#cde'; x.fillRect(0, 0, 200, 150); }
    x.fillStyle = '#642'; x.fillRect(60, 60, 100, 70);
    x.save();
    if (m % 2 === 0) { x.beginPath(); x.arc(100, 75, 70, 0, 7); x.clip(); }
    x.globalCompositeOperation = mode;
    x.fillStyle = 'rgba(0,160,90,0.7)'; x.fillRect(30, 40, 90, 60);
    x.shadowBlur = 4; x.shadowColor = 'rgba(0,0,0,0.6)'; x.shadowOffsetX = 6; x.shadowOffsetY = 4;
    x.beginPath(); x.arc(140, 60, 30, 0, 7); x.fillStyle = '#e90'; x.fill();
    x.font = '20px sans-serif'; x.fillStyle = '#306'; x.fillText('modes', 40, 130);
    x.shadowColor = 'transparent';
    x.filter = 'blur(2px)'; x.drawImage(b, 20, 20); x.filter = 'none';
    x.globalAlpha = 0.6; x.drawImage(b, 110, 90);
    x.restore();
  });
});"

# Shadows over more pixels than a record keeps.
page heavy "var x = canvas(600, 400);
x.fillStyle = '#fff'; x.fillRect(0, 0, 600, 400);
x.shadowBlur = 8; x.shadowColor = 'rgba(0,0,0,0.4)'; x.shadowOffsetX = 3; x.shadowOffsetY = 3;
for (var i = 0; i < 20; i++) { x.fillStyle = 'hsl(' + (i * 18) + ',70%,60%)'; x.fillRect((i % 5) * 60 + 2, ((i / 5) | 0) * 20 + 2, 300, 200); }"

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
# limit.  The pixels beside a hard edge (a shape's or a clip's edge), where
# the reference jumps within a pixel, may differ; where it changes by more
# than the limit but less than a jump, the picture must match one of the
# pixels around.
near() {
	# near REFERENCE PICTURE LIMIT LABEL
	/usr/bin/python3 -I - "$1" "$2" "$3" "$4" <<'PY' || failed=1
import sys

def load(path):
    data = open(path, 'rb').read()
    parts = data.split(b'\n', 3)
    width, height = map(int, parts[1].split())
    return width, height, parts[3]

first = load(sys.argv[1])
second = load(sys.argv[2])
if first[:2] != second[:2]:
    print('FAIL %s: sizes differ' % sys.argv[4])
    sys.exit(1)
width, height, a = first
b = second[2]
limit = int(sys.argv[3])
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
    print('FAIL %s: %d pixels differ by more than %d (worst %d)' % (sys.argv[4], bad, limit, worst))
    sys.exit(1)
PY
}

# Recorded, not settled.
for one in shadow light eraser; do
	render record on --render-gpu "$one" 600 400 "$work/$one.ppm"
	settles=$(stat_of "$work/$one.ppm.log" 'canvas\.settles\.count')
	passes=$(stat_of "$work/$one.ppm.log" 'gpu\.canvas\.passes\.count')
	[ "$settles" = 0 ] && [ "$passes" != 0 ] || { echo "FAIL $one settles=$settles passes=$passes"; failed=1; }
done

# The record's pixels on the CPU against the drawing into pixels, and the GPU against the CPU's.
for one in "shadow 600 400" "light 600 400" "eraser 600 400" "scenes 800 600" "heavy 600 400"; do
	set -- $one
	render cpu on --render "$1" "$2" "$3" "$work/$1.cpu.ppm"
	render record on --render "$1" "$2" "$3" "$work/$1.record.ppm"
	near "$work/$1.cpu.ppm" "$work/$1.record.ppm" 2 "$1 recorded"
	render record on --render-gpu "$1" "$2" "$3" "$work/$1.gpu.ppm"
	near "$work/$1.cpu.ppm" "$work/$1.gpu.ppm" 10 "$1 on the GPU"
done
records=$(stat_of "$work/scenes.record.ppm.log" 'canvas\.records\.count')
passes=$(stat_of "$work/scenes.gpu.ppm.log" 'gpu\.canvas\.passes\.count')
[ "$records" != 0 ] && [ "$passes" != 0 ] || { echo "FAIL scenes records=$records passes=$passes"; failed=1; }
settles=$(stat_of "$work/heavy.record.ppm.log" 'canvas\.settles\.count')
[ "$settles" != 0 ] || { echo "FAIL heavy settles=$settles"; failed=1; }

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
