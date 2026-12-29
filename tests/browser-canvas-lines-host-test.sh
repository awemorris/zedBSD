#!/bin/sh
# Checks the stroke of horizontal and vertical lines on canvas 2D, which is
# drawn as rectangles where that gives what the stroke of the path as one
# shape gives.  A grid of lines is recorded as quads, without a mask to
# upload; the lines drawn as rectangles look as fillRect draws them; and the
# strokes that must stay a shape of the path look as they do with a dash long
# enough to change nothing (which always makes them one).
# With BASE_BROWSER set to another build, the pictures of the shapes and of
# the rectangles with whole pixel edges are also compared with that build's.
# Last line: browser-canvas-lines-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-lines-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-lines-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-lines.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
failed=0

# A grid of thirty lines each way, stroked at once on each of eight frames.
cat > "$work/grid.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body style="margin:0;background:#fff">
<canvas id="c" width="600" height="400" style="display:block"></canvas>
<script>
var x = document.getElementById('c').getContext('2d');
var frame = 0;
function draw() {
  x.clearRect(0, 0, 600, 400);
  x.beginPath();
  for (var i = 0; i < 30; i++) { x.moveTo(10, 10.5 + i * 13); x.lineTo(590, 10.5 + i * 13); }
  for (var i = 0; i < 30; i++) { x.moveTo(10.5 + i * 19, 10); x.lineTo(10.5 + i * 19, 390); }
  x.strokeStyle = '#888';
  x.stroke();
  if (++frame < 8) requestAnimationFrame(draw);
}
draw();
</script>
HTML

# The cases: each a canvas of 100 by 80.  lines are x0, y0, x1, y1.  The
# draw function strokes them, fills the rectangles they are, or strokes them
# with a dash longer than any of them.
cat > "$work/cases.js" <<'JS'
function grid(xs, ys, left, top, right, bottom) {
  var lines = [];
  ys.forEach(function(y) { lines.push([left, y, right, y]); });
  xs.forEach(function(x) { lines.push([x, top, x, bottom]); });
  return lines;
}
var RECTANGLES = [
  { w: 1, lines: grid([20.5, 50.5, 80.5], [10.5, 30.5, 50.5], 5, 5, 95, 75) },
  { w: 1, lines: grid([20, 60], [10, 30], 5, 5, 95, 75) },
  { w: 2, lines: grid([20, 60], [10, 30], 5, 5, 95, 75) },
  { w: 3, lines: grid([20, 60], [10, 30], 5, 5, 95, 75) },
  { w: 0.5, lines: grid([20.25, 70.75], [10.25, 30.75], 5, 5, 95, 75) },
  { w: 1, lines: [[95, 10.25, 5, 10.25], [50.25, 75, 50.25, 5], [95, 40, 5, 40]] },
  { w: 2, cap: 'square', lines: grid([20, 60], [10, 30], 5, 5, 95, 75) },
  { w: 1, cap: 'square', lines: [[5, 10.5, 95, 10.5], [5, 40, 95, 40], [20.25, 60, 80.75, 60]] },
  { w: 2, t: [1.5, 0, 0, 2, 0, 0], lines: grid([10, 40], [8, 20], 2, 2, 60, 36) },
  { w: 2, t: [-1, 0, 0, -1.5, 100, 80], lines: grid([20, 60], [10, 30], 5, 4, 95, 48) },
  { w: 3, clip: [10, 10, 60, 50], lines: grid([10, 40, 70], [10, 30, 60], 0, 0, 100, 80) },
  { w: 1, opaque: true, color: '#f00', lines: grid([20.5, 60], [10.5, 30], 5, 5, 95, 75) },
  { w: 3, lines: grid([20, 60], [10, 30], -50, -50, 150, 130) },
  { w: 1, lines: grid([20.5], [30.5], -1000000, -1000000, 1000000, 1000000) },
  { w: 1, color: 'rgba(0, 0, 0, 0.5)', lines: [[5, 10, 95, 10], [5, 20.5, 95, 20.5], [5, 40.25, 95, 40.25]] },
  { w: 2, cap: 'square', lines: [[10, 10, 10, 10], [30, 30, 80, 30]] },
  { w: 1, alpha: 0.4, lines: [[10, 10, 90, 10], [10, 30, 90, 30], [50.5, 40, 50.5, 75]] },
  { w: 2, lines: [[5, 20, 95, 20], [5, 21, 95, 21], [40, 30, 40, 70], [41, 30, 41, 70]] },
  { w: 1, lines: [[5, 10, 95, 10], [5, 12, 95, 12], [5, 14, 95, 14]] }
];
var SHAPES = [
  { w: 5, path: [['M', 10, 10.5], ['L', 50, 10.5], ['L', 50, 60]] },
  { w: 1, lines: [[10, 30, 90, 30], [40, 30.5, 40, 70]] },
  { w: 1, lines: [[20.5, 20, 60, 20], [20, 20.5, 20, 60]] },
  { w: 1, lines: [[10, 10, 90, 10], [50.5, 10, 50.5, 70]], diagonal: [10, 20, 80, 70] },
  { w: 1, cap: 'round', lines: grid([20.5, 60], [10.5, 30], 5, 5, 95, 75) },
  { w: 3, gradient: true, lines: grid([20.5, 60], [10.5, 30], 5, 5, 95, 75) },
  { w: 3, t: [0, 1, -1, 0, 90, 0], lines: grid([20, 40], [10, 30], 5, 5, 70, 75) },
  { w: 3, circle: true, lines: grid([20, 60], [10, 30], 5, 5, 95, 75) },
  { w: 3, color: 'rgba(0, 0, 255, 0.5)', lines: grid([20, 60], [10, 30], 5, 5, 95, 75) },
  { w: 0.5, lines: [[5, 10.25, 95, 10.25], [5, 10.75, 95, 10.75]] }
];
var CLOSED = [
  { w: 3, path: [['M', 10, 10.5], ['L', 80, 10.5], ['Z'], ['M', 40, 30], ['L', 40, 70]] }
];
function draw(item, mode) {
  var canvas = document.createElement('canvas');
  canvas.width = 100;
  canvas.height = 80;
  document.body.appendChild(canvas);
  var x = canvas.getContext('2d', { alpha: !item.opaque });
  var width = item.w;
  var color = item.color || '#000';
  if (item.clip) {
    x.beginPath();
    x.rect(item.clip[0], item.clip[1], item.clip[2], item.clip[3]);
    x.clip();
  }
  if (item.circle) {
    x.beginPath();
    x.arc(50, 40, 35, 0, 7);
    x.clip();
  }
  if (item.t) x.setTransform(item.t[0], item.t[1], item.t[2], item.t[3], item.t[4], item.t[5]);
  if (item.alpha) x.globalAlpha = item.alpha;
  if (item.gradient) {
    color = x.createLinearGradient(0, 0, 100, 0);
    color.addColorStop(0, '#f00');
    color.addColorStop(1, '#00f');
  }
  x.lineWidth = width;
  x.lineCap = item.cap || 'butt';
  x.strokeStyle = color;
  x.fillStyle = color;
  if (mode === 'fill') {
    var reach = x.lineCap === 'square' ? width / 2 : 0;
    item.lines.forEach(function(line) {
      var x0 = line[0], y0 = line[1], x1 = line[2], y1 = line[3];
      if (x0 === x1 && y0 === y1) return;
      if (y0 === y1)
        x.fillRect(Math.min(x0, x1) - reach, y0 - width / 2, Math.abs(x1 - x0) + 2 * reach, width);
      else
        x.fillRect(x0 - width / 2, Math.min(y0, y1) - reach, width, Math.abs(y1 - y0) + 2 * reach);
    });
    return;
  }
  if (mode === 'dash') x.setLineDash([1000000, 1]);
  x.beginPath();
  (item.lines || []).forEach(function(line) {
    x.moveTo(line[0], line[1]);
    x.lineTo(line[2], line[3]);
  });
  if (item.diagonal) {
    x.moveTo(item.diagonal[0], item.diagonal[1]);
    x.lineTo(item.diagonal[2], item.diagonal[3]);
  }
  (item.path || []).forEach(function(step) {
    if (step[0] === 'M') x.moveTo(step[1], step[2]);
    else if (step[0] === 'L') x.lineTo(step[1], step[2]);
    else x.closePath();
  });
  x.stroke();
}
JS

page() {
	# page NAME LIST MODE: the cases of a list, five to a row.
	{
		printf '<!DOCTYPE html><meta charset="utf-8">\n'
		printf '<body style="margin:0;background:#fff;width:500px;font-size:0;line-height:0">\n<script>\n'
		cat "$work/cases.js"
		printf '%s.forEach(function(item) { draw(item, "%s"); });\n</script>\n' "$2" "$3"
	} > "$work/$1.html"
}
page rect-stroke RECTANGLES stroke
page rect-fill RECTANGLES fill
page shape-stroke SHAPES stroke
page shape-dash SHAPES dash
page closed-stroke CLOSED stroke

render() {
	# render BROWSER MODE PAGE OUTPUT
	BROWSER_CANVAS=$2 timeout 120 "$1" --render --output="$4" --width=500 --height=320 --settle-ms=1000 "$work/$3.html" > "$4.log" 2>&1 || { echo "FAIL render $3 $2 (see $4.log)"; failed=1; }
}

same() {
	# same FIRST SECOND LABEL
	cmp -s "$1" "$2" || { echo "FAIL $3 ($1 $2)"; failed=1; }
}

for mode in cpu record; do
	render "$browser" $mode rect-stroke "$work/rect-stroke.$mode.ppm"
	render "$browser" $mode rect-fill "$work/rect-fill.$mode.ppm"
	render "$browser" $mode shape-stroke "$work/shape-stroke.$mode.ppm"
	render "$browser" $mode shape-dash "$work/shape-dash.$mode.ppm"
	render "$browser" $mode closed-stroke "$work/closed-stroke.$mode.ppm"
	same "$work/rect-stroke.$mode.ppm" "$work/rect-fill.$mode.ppm" "lines as fillRect $mode"
	same "$work/shape-stroke.$mode.ppm" "$work/shape-dash.$mode.ppm" "lines as a shape $mode"
done

if [ -n "${BASE_BROWSER:-}" ]; then
	for mode in cpu record; do
		for one in shape-stroke closed-stroke; do
			render "$BASE_BROWSER" $mode $one "$work/$one.base.$mode.ppm"
			same "$work/$one.$mode.ppm" "$work/$one.base.$mode.ppm" "$one as before $mode"
		done
	done
fi

# The grid is recorded as quads of its lines, with no mask to upload (a count of 0 is not printed).
BROWSER_CANVAS=record timeout 120 "$browser" --render-gpu --stats --output="$work/grid.ppm" --width=600 --height=400 --settle-ms=2000 "$work/grid.html" > "$work/grid.log" 2>&1 || { echo "FAIL render grid (see $work/grid.log)"; failed=1; }
upload=$(grep -a '^gpu\.canvas\.upload\.bytes=\| gpu\.canvas\.upload\.bytes=' "$work/grid.log" | tail -1 | sed 's/.*gpu\.canvas\.upload\.bytes=\([0-9]*\).*/\1/')
quads=$(grep -a 'gpu\.canvas\.quads\.count=' "$work/grid.log" | tail -1 | sed 's/.*gpu\.canvas\.quads\.count=\([0-9]*\).*/\1/')
if [ "${upload:-0}" != 0 ] || [ -z "$quads" ] || [ "$quads" -ge 200 ]; then
	echo "FAIL grid upload=$upload quads=$quads"
	failed=1
fi

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
