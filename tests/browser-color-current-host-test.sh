#!/bin/sh
# Checks currentcolor inside color-mix() and the relative colors, which is the
# element's color (the parent's in color itself), and contrast-color()
# (CSS Color 5): computed values, what changes them, CSS.supports() and a
# painted pixel.
# Last line: browser-color-current-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-color-current-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-color-current.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-color-current-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>currentcolor in color functions</title>
<style>
.mix { background-color: color-mix(in srgb, currentcolor, white); }
#red { color: red; }
#relative { background-color: rgb(from currentcolor r g b); }
#itself { color: color-mix(in srgb, currentcolor, white); }
#variable { --c: color-mix(in srgb, currentcolor, black); background-color: var(--c); }
#gradient { background-image: linear-gradient(color-mix(in srgb, currentcolor 50%, transparent), red); }
#border { border: 1px solid color-mix(in srgb, currentcolor, white); }
#shadow { box-shadow: 0 0 1px color-mix(in srgb, currentcolor, white); }
#fill { fill: color-mix(in srgb, currentcolor, white); }
#scheme { background-color: light-dark(color-mix(in srgb, currentcolor, red), blue); }
#later { background-color: color-mix(in srgb, currentcolor, white); color: red; }
#plain { background-color: currentcolor; }
#inherits { background-color: inherit; color: red; }
</style>
<body>
<div id="p" style="color: green">
<div id="d" class="mix"></div>
<div id="red" class="mix"></div>
<div id="relative"></div>
<div id="itself"></div>
<div id="variable"></div>
<div id="gradient"></div>
<div id="border"></div>
<div id="shadow"></div>
<svg width="10" height="10"><rect id="fill" width="10" height="10"/></svg>
<div id="scheme"></div>
<div id="later"></div>
<div id="plain"><div id="inherits"></div></div>
<div id="c"></div>
</div>
<script>
var failed = 0;

function style(id) {
	return getComputedStyle(document.getElementById(id));
}
/* A color is right when each of its numbers is within 1 (alpha within 0.01), a color()'s fractions within 0.001. */
function near(got, want) {
	var a = got.match(/[\d.]+/g), b = want.match(/[\d.]+/g);
	if (!a || !b || a.length !== b.length || got.split('(')[0] !== want.split('(')[0]) return false;
	var fraction = got.indexOf('color(') === 0;
	return a.every(function (v, i) { return Math.abs(v - b[i]) <= (fraction ? 0.001 : i < 3 ? 1 : 0.01); });
}
function check(label, got, want) {
	if (got === want || near(got, want)) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* The first color of a gradient's or a shadow's text. */
function first(text) {
	var m = /(?:rgba?|color)\([^)]*\)/.exec(text);
	return m ? m[0] : text;
}

check('mix', style('d').backgroundColor, 'color(srgb 0.5 0.75098 0.5)');
check('own color', style('red').backgroundColor, 'color(srgb 1 0.5 0.5)');
check('relative', style('relative').backgroundColor, 'color(srgb 0 0.501961 0)');
check('color itself', style('itself').color, 'color(srgb 0.5 0.75098 0.5)');
check('through var()', style('variable').backgroundColor, 'color(srgb 0 0.25098 0)');
check('gradient stop', first(style('gradient').backgroundImage), 'color(srgb 0 0.501961 0 / 0.5)');
check('border', style('border').borderTopColor, 'color(srgb 0.5 0.75098 0.5)');
check('box-shadow', first(style('shadow').boxShadow), 'color(srgb 0.5 0.75098 0.5)');
check('fill', style('fill').fill, 'color(srgb 0.5 0.75098 0.5)');
check('light-dark', style('scheme').backgroundColor, 'color(srgb 0.5 0.25098 0)');
check('color after', style('later').backgroundColor, 'color(srgb 1 0.5 0.5)');
check('plain currentcolor inherited', style('inherits').backgroundColor, 'rgb(255, 0, 0)');

/* contrast-color(): black or white, and what is no value of it. */
var c = document.getElementById('c');
function contrast(value) {
	c.style.backgroundColor = 'rgb(1, 2, 3)';
	c.style.backgroundColor = value;
	return getComputedStyle(c).backgroundColor;
}
[['white', 'black'], ['red', 'black'], ['#767676', 'black'], ['black', 'white'], ['blue', 'white'], ['green', 'white'],
    ['currentcolor', 'white']].forEach(function (row) {
	check('contrast-color(' + row[0] + ')', contrast('contrast-color(' + row[0] + ')'),
	    row[1] === 'black' ? 'rgb(0, 0, 0)' : 'rgb(255, 255, 255)');
});
['contrast-color()', 'contrast-color(red, blue)', 'contrast-color(red blue)'].forEach(function (value) {
	check('invalid ' + value, contrast(value), 'rgb(1, 2, 3)');
});

/* CSS.supports(). */
check('supports mix', String(CSS.supports('color', 'color-mix(in srgb, currentcolor, red)')), 'true');
check('supports contrast-color', String(CSS.supports('color', 'contrast-color(red)')), 'true');
check('supports bad mix', String(CSS.supports('color', 'color-mix(in srgb, currentcolor, foo)')), 'false');

/* The specified value stays as written, and a changed color is computed with again. */
var d = document.getElementById('d');
d.style.backgroundColor = 'color-mix(in srgb, currentcolor, white)';
check('specified', d.style.getPropertyValue('background-color'), 'color-mix(in srgb, currentcolor, white)');
d.style.color = 'blue';
check('changed color', style('d').backgroundColor, 'color(srgb 0.5 0.5 1)');
d.style.color = '';
check('color back', style('d').backgroundColor, 'color(srgb 0.5 0.75098 0.5)');
document.getElementById('p').style.color = 'white';
check('changed parent', style('d').backgroundColor, 'color(srgb 1 1 1)');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html><body style="margin:0;color:green">
<div style="width:40px;height:40px;background-color:color-mix(in srgb, currentcolor, white)"></div>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
timeout 60 "$browser" --render --async --width=100 --height=100 --output="$work/paint.ppm" "$work/paint.html" > "$work/paint.out" 2>&1
"$python" -I - "$work/paint.ppm" <<'PY'
import sys

with open(sys.argv[1], 'rb') as file:
    assert file.readline().strip() == b'P6'
    width, height = map(int, file.readline().split())
    file.readline()
    data = file.read()
pixel = tuple(data[(20 * width + 20) * 3:(20 * width + 20) * 3 + 3])
if all(abs(got - want) <= 1 for got, want in zip(pixel, (128, 192, 128))):
    print('PASS painted pixel')
    sys.exit(0)
print('FAIL painted pixel: %s' % (pixel,))
sys.exit(1)
PY
painted=$?

if grep -q '^DONE PASS$' "$work/test.out" && [ "$painted" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
