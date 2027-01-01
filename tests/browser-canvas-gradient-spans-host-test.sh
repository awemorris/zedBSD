#!/bin/sh
# Checks the gradients of canvas 2D that are drawn into the canvas's pixels,
# a run of a row at a time:
#   - a shape filled at once has, pixel for pixel, the colors of the same
#     fill made one pixel at a time: linear, radial, conic, a line of no
#     length, colors that let the canvas through, the global alpha, and a
#     clip that starts inside a run;
#   - a fill of a whole canvas costs less than a pattern's, whose color is
#     found pixel by pixel.
# Last line: browser-canvas-gradient-spans-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-gradient-spans-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-gradient-spans-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-gradient-spans.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>canvas gradient spans</title>
<body style="margin:0">
<script>
var WIDTH = 150, HEIGHT = 11;

function context(width, height) {
  var canvas = document.createElement('canvas');
  canvas.width = width;
  canvas.height = height;
  return canvas.getContext('2d');
}

function stops(gradient, first, last) {
  gradient.addColorStop(0, first);
  gradient.addColorStop(0.3, '#fa3');
  gradient.addColorStop(1, last);
  return gradient;
}

var paints = {
  linear: function(x) { return stops(x.createLinearGradient(20, 1, 121, 9), '#8cf', '#203'); },
  vertical: function(x) { return stops(x.createLinearGradient(0, 0, 0, 11), '#8cf', '#fff'); },
  point: function(x) { return stops(x.createLinearGradient(5, 5, 5, 5), '#8cf', '#203'); },
  through: function(x) { return stops(x.createLinearGradient(0, 0, 150, 0), 'rgba(0,0,0,0)', 'rgba(9,99,200,.4)'); },
  radial: function(x) { return stops(x.createRadialGradient(70, 5, 4, 75, 6, 50), '#8cf', '#203'); },
  cone: function(x) { return stops(x.createRadialGradient(20, 5, 1, 120, 5, 6), '#8cf', '#203'); },
  conic: function(x) { return stops(x.createConicGradient(1, 70, 5), '#8cf', '#203'); }
};

// The first byte that differs between two canvases, or -1.
function differs(a, b) {
  var p = a.getImageData(0, 0, WIDTH, HEIGHT).data;
  var q = b.getImageData(0, 0, WIDTH, HEIGHT).data;
  for (var i = 0; i < p.length; i++) {
    if (p[i] !== q[i])
      return i;
  }
  return -1;
}

function check(label, make, alpha, left) {
  var whole = context(WIDTH, HEIGHT), single = context(WIDTH, HEIGHT);
  [whole, single].forEach(function(x) {
    x.fillStyle = '#364';
    x.fillRect(0, 0, 90, HEIGHT);
    x.fillStyle = make(x);
    x.globalAlpha = alpha;
  });
  whole.beginPath();
  whole.rect(left, 1, WIDTH - left - 2, HEIGHT - 2);
  whole.clip();
  whole.fillRect(0, 0, WIDTH, HEIGHT);
  for (var y = 1; y < HEIGHT - 1; y++) {
    for (var x = left; x < WIDTH - 2; x++)
      single.fillRect(x, y, 1, 1);
  }
  var at = differs(whole, single);
  if (at < 0)
    console.log('PASS ' + label);
  else
    console.log('FAIL ' + label + ': pixel ' + (at / 4 | 0) % WIDTH + ',' + (at / 4 / WIDTH | 0));
}

Object.keys(paints).forEach(function(kind) {
  check(kind, paints[kind], 1, 0);
  check(kind + ' faded from 7', paints[kind], 0.6, 7);
});

// The least time of a fill of a whole canvas.
function least(x) {
  var best = Infinity;
  for (var i = 0; i < 12; i++) {
    var start = performance.now();
    x.fillRect(0, 0, 1000, 700);
    x.getImageData(0, 0, 1, 1);
    best = Math.min(best, performance.now() - start);
  }
  return best;
}
var large = context(1000, 700), tile = context(16, 16);
tile.fillStyle = '#48a';
tile.fillRect(0, 0, 16, 16);
large.fillStyle = large.createPattern(tile.canvas, 'repeat');
var pattern = least(large);
large.fillStyle = stops(large.createLinearGradient(0, 0, 1000, 700), '#8cf', '#203');
var linear = least(large);
console.log((linear < pattern ? 'PASS' : 'FAIL') + ' time: linear ' + linear.toFixed(1) + ' ms, pattern ' + pattern.toFixed(1) + ' ms');
console.log('END');
</script>
HTML

# Drawn into pixels at once, and through a canvas's record.
failed=0
for way in cpu record; do
	BROWSER_CANVAS=$way timeout 120 "$browser" --run --threads --width=200 --height=100 \
	    --output="$work/$way.ppm" "$work/test.html" > "$work/$way.log" 2>&1
	grep -a -E '(PASS|FAIL) ' "$work/$way.log" | sed "s/^/$way: /"
	count=$(grep -a -c 'PASS ' "$work/$way.log")
	if [ "$count" -ne 15 ] || grep -a -q 'FAIL ' "$work/$way.log" || ! grep -a -q 'END' "$work/$way.log"; then
		failed=1
	fi
done

# The verdict.
if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
