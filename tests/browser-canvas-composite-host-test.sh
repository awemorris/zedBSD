#!/bin/sh
# Checks globalCompositeOperation of canvas 2D: every mode's color at pixels
# only the destination covers, both cover, only the source covers and neither,
# with and without alpha, against the compositing and blending formulas; the
# clip; which drawings of nothing clear the clip under the modes that change
# every pixel of it; and the values the attribute takes.
# Last line: browser-canvas-composite-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-composite-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-composite-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-composite.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<canvas id="c" width="40" height="10"></canvas>
<script>
var MODES = ['source-over', 'source-in', 'source-out', 'source-atop', 'destination-over', 'destination-in',
  'destination-out', 'destination-atop', 'lighter', 'copy', 'xor', 'multiply', 'screen', 'overlay', 'darken',
  'lighten', 'color-dodge', 'color-burn', 'hard-light', 'soft-light', 'difference', 'exclusion', 'hue',
  'saturation', 'color', 'luminosity', 'clear'];
function pixel(x, at) {
  var p = x.getImageData(at, 5, 1, 1).data;
  return p[0] + ' ' + p[1] + ' ' + p[2] + ' ' + p[3];
}
function fresh(options) {
  var canvas = document.createElement('canvas');
  canvas.width = 40;
  canvas.height = 10;
  return canvas.getContext('2d', options);
}
// Every mode: the destination over columns 0 to 19, the source over 10 to 29.
[true, false].forEach(function (alpha) {
  MODES.forEach(function (mode) {
    var x = fresh({ alpha: alpha });
    x.fillStyle = 'rgba(40, 160, 220, 0.6)';
    x.fillRect(0, 0, 20, 10);
    x.globalCompositeOperation = mode;
    x.globalAlpha = 0.9;
    x.fillStyle = 'rgba(220, 90, 30, 0.8)';
    x.fillRect(10, 0, 20, 10);
    console.log('MODE ' + (alpha ? 'alpha' : 'opaque') + ' ' + mode + ' ' + pixel(x, 5) + ' ' + pixel(x, 15) + ' ' + pixel(x, 25) + ' ' + pixel(x, 35));
  });
});
// A clip that is not a box of pixels: source-in keeps what is outside it.
(function () {
  var x = fresh();
  x.fillStyle = '#f00';
  x.fillRect(0, 0, 40, 10);
  x.beginPath();
  x.arc(20, 5, 4, 0, 7);
  x.clip();
  x.globalCompositeOperation = 'source-in';
  x.fillStyle = '#00f';
  x.fillRect(100, 100, 1, 1);
  console.log('CLIP ' + pixel(x, 2) + ' ' + pixel(x, 20));
})();
// What a drawing of nothing does under source-in: clears the clip, or changes nothing.
var blank = document.createElement('canvas');
blank.width = 5;
blank.height = 5;
var drawnNothing = document.createElement('canvas');
drawnNothing.getContext('2d');
var pattern = document.createElement('canvas');
pattern.width = 4;
pattern.height = 4;
pattern.getContext('2d').fillRect(0, 0, 4, 4);
var NOTHING = {
  outside: function (x) { x.fillRect(100, 100, 5, 5); },
  zeroWidth: function (x) { x.fillRect(5, 1, 0, 5); },
  transparent: function (x) { x.fillStyle = 'rgba(0, 0, 0, 0)'; x.fillRect(0, 0, 40, 10); },
  noAlpha: function (x) { x.globalAlpha = 0; x.fillRect(0, 0, 40, 10); },
  noStops: function (x) { x.fillStyle = x.createLinearGradient(0, 0, 40, 0); x.fillRect(0, 0, 40, 10); },
  emptyText: function (x) { x.fillText('', 5, 5); },
  spaces: function (x) { x.fillText('   ', 5, 5); },
  noContext: function (x) { x.drawImage(blank, 0, 0); },
  undrawn: function (x) { x.drawImage(drawnNothing, 0, 0); },
  collinear: function (x) { x.beginPath(); x.moveTo(1, 1); x.lineTo(5, 5); x.lineTo(9, 9); x.fill(); },
  twoLines: function (x) { x.beginPath(); x.moveTo(1, 1); x.lineTo(5, 5); x.moveTo(2, 1); x.lineTo(8, 1); x.fill(); },
  offCanvasImage: function (x) { x.drawImage(pattern, 100, 100); },
  emptyFill: function (x) { x.beginPath(); x.fill(); },
  emptyStroke: function (x) { x.beginPath(); x.stroke(); },
  lineFill: function (x) { x.beginPath(); x.moveTo(1, 1); x.lineTo(5, 5); x.fill(); },
  pointStroke: function (x) { x.beginPath(); x.moveTo(3, 3); x.lineTo(3, 3); x.stroke(); },
  zeroStrokeRect: function (x) { x.strokeRect(3, 3, 0, 0); },
  flatMatrix: function (x) { x.setTransform(0, 0, 0, 0, 0, 0); x.fillRect(0, 0, 40, 10); x.setTransform(1, 0, 0, 1, 0, 0); },
  emptyClip: function (x) { x.beginPath(); x.clip(); x.fillRect(100, 100, 1, 1); },
  notFinite: function (x) { x.fillRect(NaN, 0, 4, 4); x.strokeRect(0, Infinity, 4, 4); x.fillText('a', NaN, 3); },
  zeroImage: function (x) { x.drawImage(pattern, 0, 0, 0, 5); },
  sourceOutside: function (x) { x.drawImage(pattern, 10, 10, 2, 2, 0, 0, 5, 5); }
};
Object.keys(NOTHING).forEach(function (name) {
  var x = fresh();
  x.fillStyle = '#f00';
  x.fillRect(0, 0, 40, 10);
  x.fillStyle = '#000';
  x.globalCompositeOperation = 'source-in';
  NOTHING[name](x);
  console.log('NOTHING ' + name + ' ' + pixel(x, 30));
});
// Translucent lines that cross are one shape: the crossing is as dark as the rest.
(function () {
  var x = fresh();
  x.globalCompositeOperation = 'lighter';
  x.strokeStyle = 'rgba(100, 0, 0, 0.5)';
  x.lineWidth = 4;
  x.beginPath();
  x.moveTo(0, 5);
  x.lineTo(40, 5);
  x.moveTo(20, 0);
  x.lineTo(20, 10);
  x.stroke();
  console.log('CROSS ' + pixel(x, 5) + ' ' + pixel(x, 20));
})();
// A gradient and a picture drawn with a global alpha, kept where the canvas is drawn.
(function () {
  var x = fresh();
  x.fillStyle = 'rgba(0, 0, 255, 1)';
  x.fillRect(0, 0, 20, 10);
  x.globalCompositeOperation = 'source-atop';
  x.globalAlpha = 0.5;
  var gradient = x.createLinearGradient(0, 0, 40, 0);
  gradient.addColorStop(0, '#0f0');
  gradient.addColorStop(1, '#0f0');
  x.fillStyle = gradient;
  x.fillRect(0, 0, 40, 10);
  console.log('GRADIENT ' + pixel(x, 5) + ' ' + pixel(x, 30));
  x.globalAlpha = 1;
  x.globalCompositeOperation = 'destination-out';
  x.drawImage(pattern, 4, 3);
  console.log('PICTURE ' + pixel(x, 5) + ' ' + pixel(x, 12));
})();
// The attribute: what it takes, what it ignores, and save, restore and reset.
(function () {
  var x = fresh();
  var taken = ['multiply', 'clear', 'normal', 'xor'].map(function (value) {
    x.globalCompositeOperation = value;
    return x.globalCompositeOperation;
  });
  x.globalCompositeOperation = 'screen';
  ['MULTIPLY', ' multiply', '', 'plus-lighter', 'source', 'destination'].forEach(function (value) { x.globalCompositeOperation = value; });
  taken.push(x.globalCompositeOperation);
  x.save();
  x.globalCompositeOperation = 'copy';
  x.restore();
  taken.push(x.globalCompositeOperation);
  x.reset();
  taken.push(x.globalCompositeOperation);
  var offscreen = new OffscreenCanvas(8, 8).getContext('2d');
  offscreen.fillStyle = '#f00';
  offscreen.fillRect(0, 0, 8, 8);
  offscreen.globalCompositeOperation = 'destination-out';
  offscreen.fillRect(0, 0, 4, 8);
  taken.push(offscreen.globalCompositeOperation, offscreen.getImageData(1, 1, 1, 1).data[3], offscreen.getImageData(6, 1, 1, 1).data[3]);
  console.log('ATTRIBUTE ' + taken.join(' '));
})();
</script>
HTML

"$browser" --run --settle-ms=2000 "$work/page.html" > "$work/page.log" 2>&1 || { echo "$name: FAIL (run)"; exit 1; }

/usr/bin/python3 - "$work/page.log" <<'PY'
import sys

lines = [l.split() for l in open(sys.argv[1], encoding='utf-8', errors='replace') if l.split(' ', 1)[0] in ('MODE', 'CLIP', 'NOTHING', 'CROSS', 'GRADIENT', 'PICTURE', 'ATTRIBUTE')]
bad = 0

def fail(message):
    global bad
    bad += 1
    if bad <= 30:
        print('FAIL', message)

# The formulas of Compositing and Blending Level 1 (colors 0 to 1, straight).
def lum(c): return 0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2]
def clip_color(c):
    l = lum(c); n = min(c); x = max(c)
    if n < 0: c = [l + (v - l) * l / (l - n) for v in c]
    if x > 1: c = [l + (v - l) * (1 - l) / (x - l) for v in c]
    return c
def set_lum(c, l):
    d = l - lum(c)
    return clip_color([v + d for v in c])
def sat(c): return max(c) - min(c)
def set_sat(c, s):
    order = sorted(range(3), key=lambda i: c[i])
    lo, mid, hi = order
    out = [0.0, 0.0, 0.0]
    if c[hi] > c[lo]:
        out[mid] = (c[mid] - c[lo]) * s / (c[hi] - c[lo])
        out[hi] = s
    return out
def soft(b, s):
    if s <= 0.5: return b - (1 - 2 * s) * b * (1 - b)
    d = ((16 * b - 12) * b + 4) * b if b <= 0.25 else b ** 0.5
    return b + (2 * s - 1) * (d - b)
def dodge(b, s):
    if b == 0: return 0.0
    if s == 1: return 1.0
    return min(1.0, b / (1 - s))
def burn(b, s):
    if b == 1: return 1.0
    if s == 0: return 0.0
    return 1 - min(1.0, (1 - b) / s)
def hard(b, s): return b * 2 * s if s <= 0.5 else b + (2 * s - 1) - b * (2 * s - 1)
SEPARABLE = {
    'multiply': lambda b, s: b * s, 'screen': lambda b, s: b + s - b * s,
    'overlay': lambda b, s: hard(s, b), 'darken': min, 'lighten': max,
    'color-dodge': dodge, 'color-burn': burn, 'hard-light': hard, 'soft-light': soft,
    'difference': lambda b, s: abs(b - s), 'exclusion': lambda b, s: b + s - 2 * b * s,
}
def blend(mode, b, s):
    if mode in SEPARABLE: return [SEPARABLE[mode](b[i], s[i]) for i in range(3)]
    if mode == 'hue': return set_lum(set_sat(s, sat(b)), lum(b))
    if mode == 'saturation': return set_lum(set_sat(b, sat(s)), lum(b))
    if mode == 'color': return set_lum(s, lum(b))
    return set_lum(b, lum(s))
FACTORS = {
    'source-over': lambda sa, da: (1, 1 - sa), 'source-in': lambda sa, da: (da, 0),
    'source-out': lambda sa, da: (1 - da, 0), 'source-atop': lambda sa, da: (da, 1 - sa),
    'destination-over': lambda sa, da: (1 - da, 1), 'destination-in': lambda sa, da: (0, sa),
    'destination-out': lambda sa, da: (0, 1 - sa), 'destination-atop': lambda sa, da: (1 - da, sa),
    'lighter': lambda sa, da: (1, 1), 'copy': lambda sa, da: (1, 0), 'xor': lambda sa, da: (1 - da, 1 - sa),
}
def composite(mode, source, backdrop, opaque):
    # source and backdrop: (r, g, b, a), straight, 0 to 255; returns premultiplied 0 to 255.
    cs = [v / 255 for v in source[:3]]; sa = source[3] / 255
    cb = [v / 255 for v in backdrop[:3]]; da = 1.0 if opaque else backdrop[3] / 255
    if mode == 'clear':
        sa = 1.0 if source[3] else 0.0
        mode = 'destination-out'
    if mode in FACTORS:
        fa, fb = FACTORS[mode](sa, da)
        co = [sa * fa * cs[i] + da * fb * cb[i] for i in range(3)]
        ao = sa * fa + da * fb
    else:
        mixed = blend(mode, cb, cs)
        co = [sa * (1 - da) * cs[i] + sa * da * mixed[i] + (1 - sa) * da * cb[i] for i in range(3)]
        ao = sa + da - sa * da
    ao = min(1.0, ao)
    co = [min(v, 1.0) for v in co]
    if opaque: ao = 1.0
    return [v * 255 for v in co] + [ao * 255]

def premultiplied(rgba):
    return [rgba[i] * rgba[3] / 255 for i in range(3)] + [rgba[3]]

destination = (40, 160, 220, 153)
# rgba(220, 90, 30, 0.8) with a global alpha of 0.9.
source = (220, 90, 30, 204 * 0.9)
empty = (0, 0, 0, 0)
modes = 0
for words in lines:
    if words[0] != 'MODE': continue
    modes += 1
    alpha, mode = words[1], words[2]
    opaque = alpha == 'opaque'
    values = [int(v) for v in words[3:]]
    black = (0, 0, 0, 255)
    ground = black if opaque else empty
    # What the canvas holds before the source: the destination drawn over the ground.
    first = composite('source-over', destination, ground, opaque)
    held = [first[i] / (first[3] / 255) if first[3] else 0 for i in range(3)] + [first[3]]
    places = [
        ('destination only', held, empty),
        ('both', held, source),
        ('source only', ground, source),
        ('neither', ground, empty),
    ]
    whole = mode in ('source-in', 'source-out', 'destination-in', 'destination-atop', 'copy')
    for index, (place, backdrop, paint) in enumerate(places):
        got = premultiplied(values[index * 4:index * 4 + 4])
        if paint == empty and not whole:
            want = premultiplied(backdrop)
        else:
            want = composite(mode, paint, backdrop, opaque)
        if any(abs(got[i] - want[i]) > 2.5 for i in range(4)):
            fail('%s %s %s: got %s want %s' % (alpha, mode, place, [round(v) for v in got], [round(v) for v in want]))
if modes != 54:
    fail('modes %d' % modes)

def find(key):
    return [w[1:] for w in lines if w[0] == key]

def expect(key, want, note=''):
    rows = find(key)
    if not rows or ' '.join(rows[0]) != want:
        fail('%s: got %s want %s %s' % (key, rows, want, note))

expect('CLIP', '255 0 0 255 0 0 0 0')
rows = {w[0]: ' '.join(w[1:]) for w in find('NOTHING')}
cleared = ['outside', 'zeroWidth', 'transparent', 'noAlpha', 'noStops', 'emptyText', 'spaces', 'noContext', 'undrawn', 'collinear', 'twoLines', 'offCanvasImage']
kept = ['emptyFill', 'emptyStroke', 'lineFill', 'pointStroke', 'zeroStrokeRect', 'flatMatrix', 'emptyClip', 'notFinite', 'zeroImage', 'sourceOutside']
for name in cleared:
    if rows.get(name) != '0 0 0 0': fail('nothing %s should clear: %s' % (name, rows.get(name)))
for name in kept:
    if rows.get(name) != '255 0 0 255': fail('nothing %s should keep: %s' % (name, rows.get(name)))
cross = find('CROSS')
if not cross or cross[0][0:4] != cross[0][4:8] or cross[0][3] != '128':
    fail('crossing lines: %s' % cross)
def near(key, want):
    rows = find(key)
    values = [int(v) for v in rows[0]] if rows else []
    if len(values) != len(want) or any(abs(values[i] - want[i]) > 1 for i in range(len(want))):
        fail('%s: got %s want %s' % (key, rows, want))

# Half green atop blue, nothing where nothing was; then a black picture takes its pixels out.
near('GRADIENT', [0, 128, 128, 255, 0, 0, 0, 0])
near('PICTURE', [0, 0, 0, 0, 0, 128, 128, 255])
expect('ATTRIBUTE', 'multiply clear source-over xor screen screen source-over destination-out 0 255')
sys.exit(1 if bad else 0)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
