#!/bin/sh
# Checks where the characters of an SVG <text> are placed by the lists of x, y,
# dx, dy and rotate of the <text> and its <tspan>, how text-anchor moves each
# chunk, how white space is kept or folded, and that getBBox and
# elementFromPoint see the same places as the drawing.
# Last line: browser-svg-text-positions-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-text-positions-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-text-positions}
name=browser-svg-text-positions-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failures=0

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG text positions</title>
<style>body { margin: 0; } svg { display: block; font: 16px monospace; }</style>
<body><div id="box"></div>
<script>
var failed = 0;
function check(label, good, detail) {
	console.log((good ? 'PASS ' : 'FAIL ') + label + ' ' + (detail === undefined ? '' : detail));
	if (!good) failed = 1;
}
function near(label, got, want) { check(label, Math.abs(got - want) <= 0.6, 'got ' + got + ' want ' + want); }
/* A new svg with one markup; gives its first element. */
function show(markup) {
	box.innerHTML = '<svg width="400" height="300">' + markup + '</svg>';
	return box.firstChild.firstElementChild;
}
function inside(el, x, y) {
	var e = document.elementFromPoint(x, y);
	return e !== null && el.contains(e);
}
/* A character's cell begins at x on the baseline y: both its ends are the text's. */
function cell(label, el, x, y) {
	check(label, inside(el, x + 1, y - 4) && inside(el, x + w - 1, y - 4), 'at ' + x + ',' + y);
}
/* A turned character's cell: the middle of it, turned by degrees about its origin. */
function turned(label, el, x, y, degrees) {
	var c = Math.cos(degrees * Math.PI / 180), s = Math.sin(degrees * Math.PI / 180);
	var px = w / 2, py = -4;
	check(label, inside(el, x + c * px - s * py, y + s * px + c * py), 'at ' + x + ',' + y + ' turned ' + degrees);
}
function empty(label, el, x, y) { check(label, !inside(el, x, y - 4), 'at ' + x + ',' + y); }

var plain = show('<text x="10" y="20">a</text>').getBBox();
var w = plain.width, asc = 20 - plain.y, desc = plain.y + plain.height - 20;
check('width', w > 5 && w < 15, 'w ' + w);

/* x of each character. */
var t = show('<text x="10 40 70" y="20">abcd</text>');
cell('x-a', t, 10, 20);
cell('x-b', t, 40, 20);
cell('x-c', t, 70, 20);
cell('x-d', t, 70 + w, 20);
empty('x-gap-1', t, 30, 20);
empty('x-gap-2', t, 60, 20);
near('x-left', t.getBBox().x, 10);
near('x-right', t.getBBox().x + t.getBBox().width, 70 + 2 * w);

t = show('<text x="10 40 70" y="20">a b c</text>');
cell('space-a', t, 10, 20);
cell('space-b', t, 70, 20);
cell('space-c', t, 70 + 2 * w, 20);
near('space-right', t.getBBox().x + t.getBBox().width, 70 + 3 * w);

/* x, y, dx and dy together. */
t = show('<text x="10 30" y="180 190 200" dx="1 2 3" dy="0 4">abcd</text>');
cell('xy-a', t, 11, 180);
cell('xy-b', t, 32, 194);
cell('xy-c', t, 32 + w + 3, 200);
cell('xy-d', t, 32 + 2 * w + 3, 200);
near('xy-right', t.getBBox().x + t.getBBox().width, 32 + 3 * w + 3);
near('xy-top', t.getBBox().y, 180 - asc);
near('xy-bottom', t.getBBox().y + t.getBBox().height, 200 + desc);

/* A tspan's lists, and the outer lists where it has none. */
t = show('<text x="10 30 50 70" y="100" rotate="0 30">a<tspan x="100" dx="1 1" rotate="5">bc</tspan>de</text>');
turned('tspan-a', t, 10, 100, 0);
turned('tspan-b', t, 101, 100, 5);
turned('tspan-c', t, 51, 100, 5);
turned('tspan-d', t, 70, 100, 30);
turned('tspan-e', t, 70 + w, 100, 30);
empty('tspan-not-at-30', t, 30, 100);

/* A text-anchor of each chunk. */
t = show('<text x="100 200" y="20" text-anchor="middle">abcd</text>');
cell('middle-a', t, 100 - w / 2, 20);
cell('middle-b', t, 200 - 1.5 * w, 20);
cell('middle-d', t, 200 + 0.5 * w, 20);
near('middle-left', t.getBBox().x, 100 - w / 2);
near('middle-right', t.getBBox().x + t.getBBox().width, 200 + 1.5 * w);

t = show('<text x="100" y="20" text-anchor="end">ab <tspan x="200">c</tspan></text>');
cell('end-a', t, 100 - 3 * w, 20);
cell('end-c', t, 200 - w, 20);
near('end-left', t.getBBox().x, 100 - 3 * w);
near('end-right', t.getBBox().x + t.getBBox().width, 200);

t = show('<text x="100" y="20">ab <tspan x="200" text-anchor="end">cd</tspan>e</text>');
cell('tail-a', t, 100, 20);
cell('tail-c', t, 200 - 3 * w, 20);
cell('tail-e', t, 200 - w, 20);
near('tail-left', t.getBBox().x, 100);
near('tail-right', t.getBBox().x + t.getBBox().width, 200);

/* A list with a value that cannot be read is no list. */
t = show('<text x="10 zz" y="20">ab</text>');
near('bad-left', t.getBBox().x, 0);
near('bad-width', t.getBBox().width, 2 * w);

/* A character outside the BMP is one character. */
t = show('<text x="10 40 70" y="20">\u{1F600}ab</text>');
cell('emoji-a', t, 40, 20);
cell('emoji-b', t, 70, 20);

/* More chunks than any fixed number: each of a hundred characters ends at its own x. */
var places = [];
for (var i = 0; i < 100; i++) places.push(10 + 3 * i);
t = show('<text x="' + places.join(' ') + '" y="20" text-anchor="end">' + 'abcdefghij'.repeat(10) + '</text>');
near('many-right', t.getBBox().x + t.getBBox().width, 307);

/* Turned characters. */
t = show('<text x="100" y="100" rotate="90">a</text>');
var box90 = t.getBBox();
near('rotate-width', box90.width, plain.height);
near('rotate-height', box90.height, plain.width);
check('rotate-hit', inside(t, 100 + asc - 2, 100 + w / 2), 'turned place');
check('rotate-miss', !inside(t, 100 + w / 2, 100 - asc / 2), 'unturned place');
t = show('<text x="10" y="100" rotate="0 90">ab</text>');
near('rotate-list-left', t.getBBox().x, 10);
near('rotate-list-right', t.getBBox().x + t.getBBox().width, 10 + w + asc);
near('rotate-list-top', t.getBBox().y, 100 - asc);
near('rotate-list-bottom', t.getBBox().y + t.getBBox().height, 100 + Math.max(desc, w));

/* White space: newlines are spaces, and CSS white-space keeps them as xml:space does. */
t = show('<text x="10" y="20">a\nb</text>');
near('newline-width', t.getBBox().width, 3 * w);
t = show('<text x="10" y="20" style="white-space:pre">  ab</text>');
near('pre-width', t.getBBox().width, 4 * w);
t = show('<text x="10" y="20" xml:space="preserve">  ab</text>');
near('preserve-width', t.getBBox().width, 4 * w);
t = show('<text x="10" y="20">  ab  </text>');
near('collapsed-width', t.getBBox().width, 2 * w);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
grep -q '^DONE PASS$' "$work/test.out" || failures=$((failures + 1))

# The drawing: characters placed by the lists, against one <text> for each, turned by a transform.
cat > "$work/list.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>body { margin: 0; background: #fff; } svg { display: block; font: 32px monospace; }</style>
<svg width="200" height="120">
<text x="10 40 70" y="30 50 40" rotate="0 30 -45">abc</text>
<text x="120" y="80" rotate="20">&#x1F600;</text>
</svg>
HTML
cat > "$work/each.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>body { margin: 0; background: #fff; } svg { display: block; font: 32px monospace; }</style>
<svg width="200" height="120">
<text x="10" y="30">a</text>
<text x="40" y="50" transform="rotate(30 40 50)">b</text>
<text x="70" y="40" transform="rotate(-45 70 40)">c</text>
<text x="120" y="80" transform="rotate(20 120 80)">&#x1F600;</text>
</svg>
HTML
for page in list each; do
	timeout 30 "$browser" --render --width=200 --height=120 --output="$work/$page.ppm" "$work/$page.html" > "$work/$page.log" 2>&1 || failures=$((failures + 1))
done

/usr/bin/python3 -I - "$work/list.ppm" "$work/each.ppm" <<'PY' || failures=$((failures + 1))
import sys

w, h = 200, 120
def load(path):
    return open(path, 'rb').read()[-w * h * 3:]

a, b = load(sys.argv[1]), load(sys.argv[2])
bad = 0
def compare(label, x0, x1):
    global bad
    worst = differing = inked = 0
    for y in range(h):
        for x in range(x0, x1):
            i = (y * w + x) * 3
            worst = max(worst, max(abs(a[i + k] - b[i + k]) for k in range(3)))
            inked += 1 if min(b[i:i + 3]) < 250 else 0
    good = worst <= 8 and inked > 50
    print('PASS' if good else 'FAIL', label, 'worst', worst, 'inked', inked)
    bad += 0 if good else 1

compare('picture-letters', 0, 108)
compare('picture-emoji', 108, 200)
sys.exit(1 if bad else 0)
PY

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
